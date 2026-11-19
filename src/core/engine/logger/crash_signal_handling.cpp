/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "engine/logger/crash_signal_handling.h"

#include "base/log_util.h"
#include "engine/thread_tools.h"

// Handlers are not installed on OHOS until the unwinder is validated on
// target boards (same gate for backward-cpp and the selfdev handler).
#if !defined(__OHOS__) && !defined(__OHOS)
#define IBMW_CRASH_SIGNAL_HANDLING_ENABLED 1
#else
#define IBMW_CRASH_SIGNAL_HANDLING_ENABLED 0
#endif

#if defined(IBMW_SELFDEV_CRASH_HANDLER)
#define IBMW_CRASH_SIGNAL_HANDLING_HAS_BACKWARD 0
#include <string_view>

#include "ibmw_selfdev/crash_handler/crash_handler.h"
#else
#define IBMW_CRASH_SIGNAL_HANDLING_HAS_BACKWARD IBMW_CRASH_SIGNAL_HANDLING_ENABLED
#endif

#if IBMW_CRASH_SIGNAL_HANDLING_HAS_BACKWARD
#include <execinfo.h>

#include "backward.hpp"
#endif

#include <errno.h>
#include <csignal>
#include <ucontext.h>
#include <unistd.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace ibmw::runtime::core::logger {

#if defined(IBMW_SELFDEV_CRASH_HANDLER)

void CrashSignalHandling::ReportToLog(const char* report, size_t len, void*)
{
    MW_ERROR("Crash signal handling stacktrace: \n{}", std::string_view(report, len));
    // The handler ends the process as soon as this returns.
    RunCrashFlush();
}

CrashSignalHandling::CrashSignalHandling()
{
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    // Counted once installed: a constructor that throws has no destructor.
    if (instances_ != 0) {
        ++instances_;
        return;
    }
#if IBMW_CRASH_SIGNAL_HANDLING_ENABLED
    ibmw::selfdev::crash::Options options;
    options.alt_stack_size = 1024 * 1024 * 8; // same as the backward-cpp path
    options.report_callback = &ReportToLog;
    // The raw report also goes to stderr (async-signal-safe) in case logging
    // itself is what crashed.
    options.output_fd = STDERR_FILENO;
    // Install() replaces the calling thread's alternate stack; the last owner
    // puts this one back.
    (void)sigaltstack(nullptr, &selfdev_previous_alt_stack_);
    selfdev_alt_stack_thread_ = std::this_thread::get_id();
    (void)ibmw::selfdev::crash::Install(options);
    stack_t installed{};
    if (sigaltstack(nullptr, &installed) == 0 && (installed.ss_flags & SS_DISABLE) == 0) {
        selfdev_alt_stack_ = installed.ss_sp;
    }
    util::EnableAltSignalStacks(true); // executor threads started from now on
#endif
    instances_ = 1;
}

CrashSignalHandling::~CrashSignalHandling()
{
    // An earlier owner leaves everything to the owners still alive.
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    if (--instances_ != 0) {
        return;
    }
#if IBMW_CRASH_SIGNAL_HANDLING_ENABLED
    util::EnableAltSignalStacks(false);
    // Restores the actions from before Install() where the handler is still
    // ours, so no crash reports through a logger that is gone.
    ibmw::selfdev::crash::Uninstall();
    // The selfdev stack itself is never freed (another thread may still be on
    // it); only the installing thread can switch back.
    stack_t current{};
    if (selfdev_alt_stack_ != nullptr && std::this_thread::get_id() == selfdev_alt_stack_thread_ &&
        sigaltstack(nullptr, &current) == 0 && current.ss_sp == selfdev_alt_stack_ &&
        (current.ss_flags & SS_DISABLE) == 0) {
        if ((selfdev_previous_alt_stack_.ss_flags & SS_DISABLE) != 0) {
            stack_t off{};
            off.ss_flags = SS_DISABLE;
            (void)sigaltstack(&off, nullptr);
        } else {
            (void)sigaltstack(&selfdev_previous_alt_stack_, nullptr);
        }
    }
    selfdev_alt_stack_ = nullptr;
#endif
    PublishLogger(nullptr);
}

#elif IBMW_CRASH_SIGNAL_HANDLING_HAS_BACKWARD

std::vector<int> DefaultSignals()
{
    return backward::SignalHandling::make_default_signals();
}

CrashSignalHandling::CrashSignalHandling()
{
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    // Counted once installed: a constructor that throws has no destructor.
    if (instances_ != 0) {
        ++instances_;
        return;
    }
    InstallHandlers(DefaultSignals());
    util::EnableAltSignalStacks(true); // executor threads started from now on
    instances_ = 1;
}

CrashSignalHandling::~CrashSignalHandling()
{
    // An earlier owner leaves everything to the owners still alive.
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    if (--instances_ != 0) {
        return;
    }
    util::EnableAltSignalStacks(false);
    for (auto it = previous_actions_.rbegin(); it != previous_actions_.rend(); ++it) {
        struct sigaction current;
        // SA_RESETHAND or a later installer may have replaced ours: keep that.
        if (sigaction(it->first, nullptr, &current) == 0 && (current.sa_flags & SA_SIGINFO) != 0 &&
            current.sa_sigaction == &SigHandler) {
            (void)sigaction(it->first, &it->second, nullptr);
        }
    }
    previous_actions_.clear();
    PublishLogger(nullptr);

    if (alt_stack_ == nullptr) {
        return;
    }
    // The alternate stack belongs to the installing thread. Free it only when
    // that thread can switch back to its previous one; otherwise the kernel
    // may still use it, so it stays allocated for the process lifetime.
    stack_t current{};
    if (std::this_thread::get_id() != alt_stack_thread_ || sigaltstack(nullptr, &current) != 0 ||
        current.ss_sp != alt_stack_ || sigaltstack(&previous_alt_stack_, nullptr) != 0) {
        alt_stack_ = nullptr; // leaked on purpose
        return;
    }
    std::free(alt_stack_);
    alt_stack_ = nullptr;
}

namespace {
constexpr size_t MAX_STACK_FRAMES = 32;

// Program counter at the fault, or nullptr where it is not known.
void* FaultingPc(void* _ctx)
{
    ucontext_t* uctx = static_cast<ucontext_t*>(_ctx);
    void* errorAddr = nullptr;

#ifdef REG_RIP         // x86_64
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_RIP]);
#elif defined(REG_EIP) // x86_32
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_EIP]);
#elif defined(__arm__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.arm_pc);
#elif defined(__aarch64__)
#if defined(__APPLE__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__pc);
#else
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.pc);
#endif
#elif defined(__mips__)
    errorAddr = reinterpret_cast<void*>(reinterpret_cast<struct sigcontext*>(&uctx->uc_mcontext)->sc_pc);
#elif defined(__ppc__) || defined(__powerpc) || defined(__powerpc__) || defined(__POWERPC__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.regs->nip);
#elif defined(__riscv)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.__gregs[REG_PC]);
#elif defined(__s390x__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext.psw.addr);
#elif defined(__APPLE__) && defined(__x86_64__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__rip);
#elif defined(__APPLE__)
    errorAddr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__eip);
#endif

    (void)uctx;
    return errorAddr;
}
} // namespace

void CrashSignalHandling::HandleSignal(int, siginfo_t* info, void* _ctx)
{
    ucontext_t* uctx = static_cast<ucontext_t*>(_ctx);

    backward::StackTrace st;
    void* errorAddr = FaultingPc(_ctx);

    if (errorAddr) {
        st.load_from(errorAddr, MAX_STACK_FRAMES, reinterpret_cast<void*>(uctx), info->si_addr);
    } else {
        st.load_here(MAX_STACK_FRAMES, reinterpret_cast<void*>(uctx), info->si_addr);
    }
    backward::Printer printer;
    printer.address = true;
    std::stringstream ss;
    printer.print(st, ss);
    MW_ERROR("Crash signal handling signal: {}, stacktrace: \n{}", info->si_signo, ss.str());
    // SigHandler re-raises the signal right after this returns.
    RunCrashFlush();
}

namespace {
volatile sig_atomic_t g_crash_signo = 0;

void WriteStderr(const char* text, size_t size) noexcept
{
    while (size > 0) {
        const ssize_t written = write(STDERR_FILENO, text, size);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return;
        }
        text += written;
        size -= static_cast<size_t>(written);
    }
}

// Appends "0x" and `value` in hex to `out`; returns the end.
char* AppendHex(char* out, uintptr_t value) noexcept
{
    *out++ = '0';
    *out++ = 'x';
    int shift = static_cast<int>(sizeof(value) * 8) - 4;
    while (shift > 0 && ((value >> shift) & 0xf) == 0) {
        shift -= 4;
    }
    for (; shift >= 0; shift -= 4) {
        *out++ = "0123456789abcdef"[(value >> shift) & 0xf];
    }
    return out;
}

// Where it crashed (async-signal-safe; `addr` is the fault address only when
// `code` is positive, i.e. sent by the kernel) and a raw trace, one
// "binary(symbol+offset)[address]" line per frame. backtrace() is not
// async-signal-safe by the letter, only in practice once preloaded, so this
// runs under the watchdog too.
void WriteRawCrashReport(const siginfo_t* info, void* _ctx) noexcept
{
    char line[96];
    char* end = line;
    for (const char* text = "IBMW crash pc: "; *text != '\0';) {
        *end++ = *text++;
    }
    end = AppendHex(end, reinterpret_cast<uintptr_t>(FaultingPc(_ctx)));
    for (const char* text = " addr: "; *text != '\0';) {
        *end++ = *text++;
    }
    end = AppendHex(end, reinterpret_cast<uintptr_t>(info->si_addr));
    for (const char* text = " code: "; *text != '\0';) {
        *end++ = *text++;
    }
    end = AppendHex(end, static_cast<uintptr_t>(static_cast<unsigned>(info->si_code)));
    *end++ = '\n';
    WriteStderr(line, static_cast<size_t>(end - line));

    void* frames[64];
    const int count = backtrace(frames, 64);
    backtrace_symbols_fd(frames, count, STDERR_FILENO);
}

// Watchdog for a hung crash report: terminate with the original signal (now
// SIG_DFL thanks to SA_RESETHAND) so the core dump and exit status are kept.
void CrashReportTimeout(int)
{
    const int signo = g_crash_signo;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, signo);
    (void)sigprocmask(SIG_UNBLOCK, &set, nullptr);
    // Only returns if the signal could not be delivered; _exit() below covers that.
    static_cast<void>(raise(signo));
    _exit(EXIT_FAILURE);
}
} // namespace

#ifdef __GNUC__
__attribute__((noreturn))
#endif
void CrashSignalHandling::SigHandler(int signo, siginfo_t* info, void* _ctx)
{
    // Nothing below may hang the process: even a write to a stderr pipe nobody
    // reads blocks. Bound it all with a watchdog (SIGALRM is left unblocked by
    // InstallHandlers).
    g_crash_signo = signo;
    struct sigaction onTimeout;
    std::memset(&onTimeout, 0, sizeof onTimeout);
    onTimeout.sa_handler = &CrashReportTimeout;
    sigemptyset(&onTimeout.sa_mask);
    (void)sigaction(SIGALRM, &onTimeout, nullptr);
    alarm(10);

    // The raw part first: the crash is reported even if the symbolized trace
    // below never completes.
    char msg[] = "IBMW crash signal: 00\n";
    msg[sizeof(msg) - 4] = static_cast<char>('0' + (signo / 10) % 10);
    msg[sizeof(msg) - 3] = static_cast<char>('0' + signo % 10);
    WriteStderr(msg, sizeof(msg) - 1);
    WriteRawCrashReport(info, _ctx);

    // HandleSignal() allocates, symbolizes and logs, none of which is
    // async-signal-safe: if the crash happened while malloc or the log lock was
    // held it would hang. It gets a full watchdog period of its own.
    alarm(10);
    HandleSignal(signo, info, _ctx);

    // Forward the signal (SA_RESETHAND makes it use default on re-raise). raise()
    // only returns if the signal could not be delivered; _exit() below covers that.
    static_cast<void>(raise(info->si_signo));
    _exit(EXIT_FAILURE);
}

void CrashSignalHandling::EnsureAltStack()
{
    const size_t stackSize = util::kCrashAltStackSize;
    alt_stack_ = static_cast<char*>(std::malloc(stackSize));
    if (alt_stack_ == nullptr) {
        return;
    }

    stack_t ss;
    ss.ss_sp = alt_stack_;
    ss.ss_size = stackSize;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, &previous_alt_stack_) < 0) {
        std::free(alt_stack_); // never installed
        alt_stack_ = nullptr;
        return;
    }
    alt_stack_thread_ = std::this_thread::get_id();
}

void CrashSignalHandling::InstallHandlers(const std::vector<int>& signals)
{
    // Reserved first, so no handler is installed without being recorded.
    previous_actions_.reserve(signals.size());
    EnsureAltStack();
    // The first backtrace() loads libgcc_s, which allocates: do it here, not in
    // the handler.
    void* frame = nullptr;
    (void)backtrace(&frame, 1);

    for (int sig : signals) {
        struct sigaction action;
        std::memset(&action, 0, sizeof action);
        action.sa_flags = static_cast<int>(SA_SIGINFO | SA_ONSTACK | SA_NODEFER | SA_RESETHAND);
        sigfillset(&action.sa_mask);
        sigdelset(&action.sa_mask, sig);
        sigdelset(&action.sa_mask, SIGALRM); // crash-report watchdog, see SigHandler
        action.sa_sigaction = &SigHandler;

        struct sigaction previous;
        if (sigaction(sig, &action, &previous) < 0) {
            continue;
        }
        previous_actions_.emplace_back(sig, previous);
    }
}

#else

std::vector<int> DefaultSignals()
{
    return {};
}

CrashSignalHandling::CrashSignalHandling()
{
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    ++instances_;
}

CrashSignalHandling::~CrashSignalHandling()
{
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    if (--instances_ == 0) {
        PublishLogger(nullptr);
    }
}

void CrashSignalHandling::HandleSignal(int, siginfo_t*, void*) {}

void CrashSignalHandling::SigHandler(int, siginfo_t*, void*) {}

void CrashSignalHandling::EnsureAltStack() {}

void CrashSignalHandling::InstallHandlers(const std::vector<int>&) {}

#endif

void CrashSignalHandling::RefreshModules()
{
#if defined(IBMW_SELFDEV_CRASH_HANDLER) && IBMW_CRASH_SIGNAL_HANDLING_ENABLED
    ibmw::selfdev::crash::RefreshModules();
#endif
}

} // namespace ibmw::runtime::core::logger
