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

#include "ibmw_selfdev/crash_handler/crash_handler.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <cxxabi.h>
#include <dlfcn.h>
#if !defined(__APPLE__)
#include <link.h>
#endif
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

namespace ibmw::selfdev::crash {

namespace {

// The report reads the module table while a RefreshModules() may rewrite it
// (seqlock, see g_modules): such reads are discarded when g_module_seq
// changed, so ThreadSanitizer is told not to report them.
#if defined(__GNUC__) || defined(__clang__)
#define IBMW_CRASH_SEQLOCK_READER __attribute__((no_sanitize("thread")))
#else
#define IBMW_CRASH_SEQLOCK_READER
#endif

// Bounded, allocation-free string builder. Keeps buf NUL terminated. The
// last `reserve` bytes are kept free until ReleaseReserve(), so a report that
// overflows still has room for its truncation marker and trailer.
class Writer {
public:
    Writer(char* buf, size_t cap, size_t reserve = 0) noexcept
        : buf_(buf), cap_(cap), limit_(cap > reserve ? cap - reserve : 0)
    {
        if (cap_ > 0) {
            buf_[0] = '\0';
        }
    }

    void Put(const char* s) noexcept
    {
        if (s == nullptr) {
            return;
        }
        while (*s != '\0') {
            PutChar(*s++);
        }
    }

    void PutChar(char c) noexcept
    {
        if (len_ + 1 >= limit_) {
            truncated_ = true;
            return;
        }
        buf_[len_++] = c;
        buf_[len_] = '\0';
    }

    void PutHex(uintptr_t v, int minWidth) noexcept
    {
        char tmp[2 * sizeof(uintptr_t)];
        int n = 0;
        do {
            tmp[n++] = "0123456789abcdef"[v & 0xf];
            v >>= 4;
        } while (v != 0 && n < static_cast<int>(sizeof(tmp)));
        for (int i = n; i < minWidth; ++i) {
            PutChar('0');
        }
        while (n > 0) {
            PutChar(tmp[--n]);
        }
    }

    void PutDec(long long v, int minWidth = 0) noexcept
    {
        unsigned long long u = v < 0 ? 0ULL - static_cast<unsigned long long>(v) : static_cast<unsigned long long>(v);
        if (v < 0) {
            PutChar('-');
        }
        char tmp[24];
        int n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + u % 10);
            u /= 10;
        } while (u != 0);
        for (int i = n; i < minWidth; ++i) {
            PutChar('0');
        }
        while (n > 0) {
            PutChar(tmp[--n]);
        }
    }

    size_t Len() const noexcept { return len_; }

    // True when a character was dropped because the buffer was full.
    bool Truncated() const noexcept { return truncated_; }

    bool AtLineStart() const noexcept { return len_ == 0 || buf_[len_ - 1] == '\n'; }

    void ReleaseReserve() noexcept { limit_ = cap_; }

private:
    char* buf_;
    size_t cap_;
    size_t limit_;
    size_t len_ = 0;
    bool truncated_ = false;
};

// Copies the tail of src (the file name matters most) into dst.
void CopyTail(char* dst, size_t cap, const char* src) noexcept
{
    size_t len = std::strlen(src);
    size_t from = 0;
    if (len + 1 > cap) {
        from = len - (cap - 4);
        std::copy_n("...", 3, dst);
        std::copy_n(src + from, cap - 4, dst + 3);
        dst[cap - 1] = '\0';
        return;
    }
    std::copy_n(src, len + 1, dst);
}

void PutSymbolized(Writer& w, const void* pc, bool demangle) noexcept
{
    Dl_info info{};
    if (dladdr(pc, &info) == 0 || info.dli_fname == nullptr) {
        return;
    }

    const auto addr = reinterpret_cast<uintptr_t>(pc);
    w.Put("  ");
    w.Put(info.dli_fname);
    w.Put("+0x");
    w.PutHex(addr - reinterpret_cast<uintptr_t>(info.dli_fbase), 1);

    if (info.dli_sname == nullptr) {
        return;
    }
    w.Put(" (");
    char* demangled = nullptr;
    if (demangle) {
        int status = 0;
        demangled = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
    }
    w.Put(demangled != nullptr ? demangled : info.dli_sname);
    std::free(demangled);
    w.Put("+0x");
    w.PutHex(addr - reinterpret_cast<uintptr_t>(info.dli_saddr), 1);
    w.PutChar(')');
}

void PutFrame(Writer& w, size_t index, const void* pc, bool symbolize, bool demangle) noexcept
{
    w.PutChar('#');
    w.PutDec(static_cast<long long>(index), 2);
    w.Put(" pc 0x");
    w.PutHex(reinterpret_cast<uintptr_t>(pc), 2 * static_cast<int>(sizeof(uintptr_t)));
    if (symbolize) {
        PutSymbolized(w, pc, demangle);
    }
    w.PutChar('\n');
}

} // namespace

const char* SignalName(int signo) noexcept
{
    switch (signo) {
        case SIGBUS:
            return "SIGBUS";
        case SIGQUIT:
            return "SIGQUIT";
        case SIGSYS:
            return "SIGSYS";
        case SIGTRAP:
            return "SIGTRAP";
        case SIGXCPU:
            return "SIGXCPU";
        case SIGXFSZ:
            return "SIGXFSZ";
        case SIGABRT:
            return "SIGABRT";
        case SIGFPE:
            return "SIGFPE";
        case SIGILL:
            return "SIGILL";
        case SIGSEGV:
            return "SIGSEGV";
        default:
            return "UNKNOWN";
    }
}

size_t FormatFrame(char* buf, size_t bufSize, size_t index, const void* pc, bool symbolize, bool demangle) noexcept
{
    if (buf == nullptr || bufSize == 0) {
        return 0;
    }
    Writer w(buf, bufSize);
    PutFrame(w, index, pc, symbolize, demangle);
    return w.Len();
}

size_t FormatStack(char* buf, size_t bufSize, const void* const * frames, size_t count, bool symbolize,
                   bool demangle) noexcept
{
    if (buf == nullptr || bufSize == 0) {
        return 0;
    }
    Writer w(buf, bufSize);
    if (frames == nullptr) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        PutFrame(w, i, frames[i], symbolize, demangle);
    }
    return w.Len();
}

namespace {

struct UnwindState {
    void** frames;
    size_t max_frames;
    size_t skip;
    size_t count;
};

_Unwind_Reason_Code UnwindCallback(_Unwind_Context* ctx, void* arg)
{
    auto* st = static_cast<UnwindState*>(arg);
    int ipBeforeInsn = 0;
    uintptr_t pc = _Unwind_GetIPInfo(ctx, &ipBeforeInsn);
    if (pc == 0) {
        return _URC_END_OF_STACK;
    }
    if (st->skip > 0) {
        --st->skip;
        return _URC_NO_REASON;
    }
    if (st->count >= st->max_frames) {
        return _URC_END_OF_STACK;
    }
    // Return addresses point after the call; step back into the call
    // instruction so symbol and line lookups name the caller correctly.
    if (ipBeforeInsn == 0) {
        --pc;
    }
    st->frames[st->count++] = reinterpret_cast<void*>(pc);
    return _URC_NO_REASON;
}

struct Config {
    int output_fd = 2;
    size_t max_frames = 64;
    bool symbolize = true;
    ReportCallback report_callback = nullptr;
    void* report_user_data = nullptr;
    bool reraise = true;
    unsigned report_timeout_sec = 10;
};

struct SavedAction {
    int signo;
    struct sigaction action;
};

constexpr size_t kMaxSignals = 64;
constexpr size_t kReportBufSize = 64 * 1024;

// Loaded modules, recorded by Install() / RefreshModules() with
// dl_iterate_phdr so the raw part of a report can print module+offset without
// dladdr (which takes the loader lock, held e.g. while a dlopen'ed library's
// constructors run). Bounded, static; modules loaded after the last refresh
// are not in it and show as bare pcs in the raw part (the symbolized part
// still names them). Never refreshed from the handler: dl_iterate_phdr takes
// the loader lock.
constexpr size_t kMaxModules = 256;
constexpr size_t kModuleNameSize = 256;

struct ModuleEntry {
    uintptr_t begin; // lowest PT_LOAD address
    uintptr_t end;   // one past the highest PT_LOAD byte
    uintptr_t base;  // load bias (dlpi_addr): offsets are relative to it
    char name[kModuleNameSize];
};

// Two tables: Install() fills the inactive one and then publishes it, so a
// crash during a re-Install() reads a complete table. A second refresh while
// a report is being written would overwrite the table the report reads;
// g_module_seq (incremented before and after every refresh) lets the report
// detect that and print a bare pc instead of a torn entry (see CopyModule).
ModuleEntry g_modules[2][kMaxModules];
size_t g_module_count[2] = {0, 0};
// Modules that did not fit into the table (more than kMaxModules loaded).
size_t g_module_dropped[2] = {0, 0};
std::atomic<int> g_module_active{-1};
std::atomic<unsigned> g_module_seq{0};

std::mutex g_install_mu;
Config g_cfg;
SavedAction g_saved[kMaxSignals];
size_t g_saved_count = 0;
std::atomic<bool> g_installed{false};
std::atomic<long> g_handling_tid{0};
#if !defined(SYS_tgkill)
// Where SYS_tgkill is missing the watchdog hands SIGALRM over with
// pthread_kill. pthread_t need not fit an atomic, so it is published by
// g_handling_thread_set (release after the store, acquire before the read).
pthread_t g_handling_thread;
std::atomic<bool> g_handling_thread_set{false};
#endif
volatile sig_atomic_t g_handling_signo = 0;

// What the reporting thread is doing, so a fault inside the handler can say
// where the report stopped (see HandleSignal). kStageSymbolize covers every
// dladdr and __cxa_demangle call, including those that build the callback's
// report; kStageCallback is only the callback itself.
enum Stage : int { kStageNone, kStageCaller, kStageCapture, kStageRaw, kStageSymbolize, kStageCallback };
volatile sig_atomic_t g_stage = kStageNone;

// Room kept free at the end of every report buffer (see Writer) for the
// truncation marker and the "*** end of stacktrace" trailer.
constexpr size_t kReportReserve = 128;

// Signal-context storage; never freed (the kernel may still reference the
// alternate stack after Uninstall()).
char g_report[kReportBufSize];
void* g_frames[kMaxFrames + 1];
char* g_alt_stack = nullptr;
size_t g_alt_stack_size = 0;

long CurrentTid() noexcept
{
#if defined(SYS_gettid)
    return static_cast<long>(syscall(SYS_gettid));
#else
    return static_cast<long>(getpid());
#endif
}

void* PcFromContext(void* rawCtx) noexcept
{
    if (rawCtx == nullptr) {
        return nullptr;
    }
    auto* uctx = static_cast<ucontext_t*>(rawCtx);
    (void)uctx;
#if defined(REG_RIP) // x86_64
    return reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_RIP]);
#elif defined(REG_EIP) // x86_32
    return reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_EIP]);
#elif defined(__arm__)
    return reinterpret_cast<void*>(uctx->uc_mcontext.arm_pc);
#elif defined(__aarch64__) && defined(__APPLE__)
    return reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__pc);
#elif defined(__aarch64__)
    return reinterpret_cast<void*>(uctx->uc_mcontext.pc);
#elif defined(__riscv)
    return reinterpret_cast<void*>(uctx->uc_mcontext.__gregs[REG_PC]);
#elif defined(__APPLE__) && defined(__x86_64__)
    return reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__rip);
#else
    return nullptr;
#endif
}

// Return address of the frame that made the call to `pc`, when `pc` was
// reached by a call: the word at [sp] on x86_64, LR on AArch64. Reads the
// interrupted stack; a bad sp faults here (handled as a nested fault). Only
// used for an instruction-fetch fault: elsewhere [sp] is whatever the
// interrupted function keeps there (and after a stack overflow, sp points
// into the guard page).
void* CallerFromContext(void* rawCtx) noexcept
{
    if (rawCtx == nullptr) {
        return nullptr;
    }
    auto* uctx = static_cast<ucontext_t*>(rawCtx);
    (void)uctx;
#if defined(__x86_64__) && defined(REG_RSP)
    return *reinterpret_cast<void* const *>(uctx->uc_mcontext.gregs[REG_RSP]);
#elif defined(__aarch64__) && !defined(__APPLE__)
    return reinterpret_cast<void*>(uctx->uc_mcontext.regs[30]);
#else
    return nullptr;
#endif
}

// Registers ResumeAtCaller() changed, so RestoreInterruptedContext() can put
// them back. The reporting thread touches them: in its own code, in a
// nested fault and in the watchdog, which HandleWatchdog() hands over to
// that thread. Those handlers run between two of its instructions, so the
// order below is enough (the one exception, the watchdog's last-resort exit
// on another thread, runs only when the reporting thread is past the walk or
// does not take signals; see HandleWatchdog): g_moved_uctx is set after
// g_moved and before the registers change, and cleared only after they are
// put back (putting them back twice is harmless). The signal fences keep the
// compiler from moving the register writes across these points; the
// release / acquire on g_moved_uctx also orders g_moved and the registers
// for that last-resort exit on another thread.
struct MovedContext {
    uintptr_t pc;
    uintptr_t sp;
};
MovedContext g_moved{0, 0};
std::atomic<ucontext_t*> g_moved_uctx{nullptr};
static_assert(std::atomic<ucontext_t*>::is_always_lock_free);

// Makes the interrupted context look as if the bad call had returned to
// `caller`, for the stack walk only. The unwinder reads the interrupted
// registers from this context; left at a pc that is not code, libgcc's
// fallback for frames without unwind info reads the instructions at pc and
// faults. The original registers are saved and put back by
// RestoreInterruptedContext() right after the walk, so a core dump or a
// debugger still sees the faulting pc and sp.
bool ResumeAtCaller(void* rawCtx, void* caller) noexcept
{
    if (rawCtx == nullptr || caller == nullptr) {
        return false;
    }
    auto* uctx = static_cast<ucontext_t*>(rawCtx);
    (void)uctx;
#if defined(__x86_64__) && defined(REG_RSP) && defined(REG_RIP)
    g_moved = {static_cast<uintptr_t>(uctx->uc_mcontext.gregs[REG_RIP]),
               static_cast<uintptr_t>(uctx->uc_mcontext.gregs[REG_RSP])};
    g_moved_uctx.store(uctx, std::memory_order_release);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    uctx->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(caller));
    uctx->uc_mcontext.gregs[REG_RSP] += static_cast<greg_t>(sizeof(void*));
    return true;
#elif defined(__aarch64__) && !defined(__APPLE__)
    g_moved = {static_cast<uintptr_t>(uctx->uc_mcontext.pc), static_cast<uintptr_t>(uctx->uc_mcontext.sp)};
    g_moved_uctx.store(uctx, std::memory_order_release);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    uctx->uc_mcontext.pc = reinterpret_cast<uintptr_t>(caller);
    return true;
#else
    return false;
#endif
}

// Undoes ResumeAtCaller(); a no-op when the context was not moved or was
// already put back.
void RestoreInterruptedContext() noexcept
{
    ucontext_t* const uctx = g_moved_uctx.load(std::memory_order_acquire);
    if (uctx == nullptr) {
        return;
    }
#if defined(__x86_64__) && defined(REG_RSP) && defined(REG_RIP)
    uctx->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(g_moved.pc);
    uctx->uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(g_moved.sp);
#elif defined(__aarch64__) && !defined(__APPLE__)
    uctx->uc_mcontext.pc = g_moved.pc;
    uctx->uc_mcontext.sp = g_moved.sp;
#endif
    std::atomic_signal_fence(std::memory_order_seq_cst);
    g_moved_uctx.store(nullptr, std::memory_order_release);
}

void WriteAll(int fd, const char* data, size_t len) noexcept
{
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        data += n;
        len -= static_cast<size_t>(n);
    }
}

IBMW_CRASH_SEQLOCK_READER const ModuleEntry* FindModule(uintptr_t pc) noexcept
{
    const int active = g_module_active.load(std::memory_order_acquire);
    if (active < 0) {
        return nullptr;
    }
    const ModuleEntry* table = g_modules[active];
    const size_t n = g_module_count[active];
    for (size_t i = 0; i < n; ++i) {
        if (pc >= table[i].begin && pc < table[i].end) {
            return &table[i];
        }
    }
    return nullptr;
}

// Copies the module containing pc into *out. False when no module contains
// it, or when a RefreshModules() ran meanwhile (the entry may be torn): the
// caller then prints a bare pc.
IBMW_CRASH_SEQLOCK_READER bool CopyModule(uintptr_t pc, ModuleEntry* out) noexcept
{
    const unsigned seq = g_module_seq.load(std::memory_order_acquire);
    const ModuleEntry* m = FindModule(pc);
    if (m == nullptr) {
        return false;
    }
    // Byte loop instead of memcpy: the sanitizers intercept memcpy whatever
    // the function attributes, and volatile keeps it from becoming one.
    const volatile unsigned char* src = reinterpret_cast<const volatile unsigned char*>(m);
    unsigned char* dst = reinterpret_cast<unsigned char*>(out);
    for (size_t i = 0; i < sizeof(*out); ++i) {
        dst[i] = src[i];
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_module_seq.load(std::memory_order_relaxed) != seq) {
        return false;
    }
    out->name[sizeof(out->name) - 1] = '\0';
    return true;
}

// "  /system/lib64/libfoo.so+0x1b3c4 [base 0x000055d0c1a10000]" from the module table
// only (async-signal-safe, no loader lock), or `missing` when no module
// contains addr.
void PutModuleOf(Writer& w, uintptr_t addr, const char* missing) noexcept
{
    ModuleEntry m;
    if (CopyModule(addr, &m)) {
        w.Put("  ");
        w.Put(m.name);
        w.Put("+0x");
        w.PutHex(addr - m.base, 1);
        w.Put(" [base 0x");
        w.PutHex(m.base, 2 * static_cast<int>(sizeof(uintptr_t)));
        w.PutChar(']');
    } else {
        w.Put(missing);
    }
}

// "*** module table full: N modules not recorded (their frames show bare pcs)"
// when more than kMaxModules modules were loaded at the last refresh. The
// count is read under the same version check as CopyModule(): during a
// concurrent RefreshModules() the marker is left out rather than wrong.
IBMW_CRASH_SEQLOCK_READER void PutModuleTableFull(Writer& w) noexcept
{
    const unsigned seq = g_module_seq.load(std::memory_order_acquire);
    const int active = g_module_active.load(std::memory_order_acquire);
    if (active < 0) {
        return;
    }
    const size_t dropped = *static_cast<const volatile size_t*>(&g_module_dropped[active]);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_module_seq.load(std::memory_order_relaxed) != seq) {
        return;
    }
    if (dropped == 0) {
        return;
    }
    w.Put("*** module table full: ");
    w.PutDec(static_cast<long long>(dropped));
    w.Put(" modules not recorded (their frames show bare pcs)\n");
}

// "#03 pc 0x000055d0c1a2b3c4  /system/lib64/libfoo.so+0x1b3c4 [base 0x000055d0c1a10000]"
void PutRawFrame(Writer& w, size_t index, const void* pc) noexcept
{
    w.PutChar('#');
    w.PutDec(static_cast<long long>(index), 2);
    w.Put(" pc 0x");
    const auto addr = reinterpret_cast<uintptr_t>(pc);
    w.PutHex(addr, 2 * static_cast<int>(sizeof(uintptr_t)));
    PutModuleOf(w, addr, "");
    w.PutChar('\n');
}

// si_addr is a fault address only for a fault the kernel raised (si_code > 0)
// with one of the fault signals. For kill() / raise() / abort() / sigqueue()
// (si_code <= 0) the same bytes hold the sender's pid and uid, and SI_KERNEL
// (e.g. a general protection fault on x86) carries no address.
bool HasFaultAddress(int signo, const siginfo_t* info) noexcept
{
    if (info == nullptr || info->si_code <= 0) {
        return false;
    }
#if defined(SI_KERNEL)
    if (info->si_code == SI_KERNEL) {
        return false;
    }
#endif
    return signo == SIGSEGV || signo == SIGBUS || signo == SIGILL || signo == SIGFPE || signo == SIGTRAP;
}

// A seccomp trap (SIGSYS, si_code SYS_SECCOMP = 1 in the Linux ABI; glibc
// does not name it): si_call_addr is the address of the instruction after the
// system call that was refused.
bool HasCallAddress(int signo, const siginfo_t* info) noexcept
{
#if defined(__linux__) && defined(si_call_addr)
    constexpr int kSysSeccomp = 1;
    return signo == SIGSYS && info != nullptr && info->si_code == kSysSeccomp;
#else
    (void)signo;
    (void)info;
    return false;
#endif
}

// kill() / raise() / abort() / sigqueue(): si_pid and si_uid name the sender.
bool HasSender(const siginfo_t* info) noexcept
{
    if (info == nullptr) {
        return false;
    }
#if defined(SI_TKILL)
    if (info->si_code == SI_TKILL) {
        return true;
    }
#endif
    return info->si_code == SI_USER || info->si_code == SI_QUEUE;
}

// Header, async-signal-safe, written before anything touches the interrupted
// stack:
//   *** IBMW crash: signal 11 (SIGSEGV), code 1, fault addr 0x..., pc 0x..., tid N
//   *** pc 0x...  module+0x... [base 0x...]       (or "(not in a loaded module)")
// A signal sent by kill() / raise() / abort() / sigqueue() has
// "sent by pid N uid N" instead of the fault address, a seccomp SIGSYS has
// "call addr 0x..." (after the refused system call).
void PutHeader(Writer& w, int signo, const siginfo_t* info, const void* pc, long tid) noexcept
{
    const int width = 2 * static_cast<int>(sizeof(uintptr_t));
    w.Put("*** IBMW crash: signal ");
    w.PutDec(signo);
    w.Put(" (");
    w.Put(SignalName(signo));
    w.Put("), code ");
    w.PutDec(info != nullptr ? info->si_code : 0);
    if (HasFaultAddress(signo, info)) {
        w.Put(", fault addr 0x");
        w.PutHex(reinterpret_cast<uintptr_t>(info->si_addr), width);
    } else if (HasCallAddress(signo, info)) {
#if defined(si_call_addr)
        w.Put(", call addr 0x");
        w.PutHex(reinterpret_cast<uintptr_t>(info->si_call_addr), width);
#endif
    } else if (HasSender(info)) {
        w.Put(", sent by pid ");
        w.PutDec(info->si_pid);
        w.Put(" uid ");
        w.PutDec(info->si_uid);
    }
    w.Put(", pc 0x");
    w.PutHex(reinterpret_cast<uintptr_t>(pc), width);
    w.Put(", tid ");
    w.PutDec(tid);
    w.Put("\n*** pc 0x");
    w.PutHex(reinterpret_cast<uintptr_t>(pc), width);
    PutModuleOf(w, reinterpret_cast<uintptr_t>(pc), "  (not in a loaded module)");
    w.PutChar('\n');
}

// Only for an instruction-fetch fault (see HandleSignal):
//   *** caller 0x...  module+0x... [base 0x...]  (return address of the call to pc)
void PutCaller(Writer& w, const void* caller) noexcept
{
    if (caller == nullptr) {
        return;
    }
    w.Put("*** caller 0x");
    w.PutHex(reinterpret_cast<uintptr_t>(caller), 2 * static_cast<int>(sizeof(uintptr_t)));
    PutModuleOf(w, reinterpret_cast<uintptr_t>(caller), "  (not in a loaded module)");
    w.Put("  (return address of the call to pc)\n");
}

// Part 1, async-signal-safe: raw frames (module+offset from the table
// recorded at Install()). Without symbolization it ends the report.
void FormatRawFrames(Writer& w, const void* const * frames, size_t count, bool symbolize) noexcept
{
    if (symbolize) {
        w.Put("*** raw stacktrace (no symbol lookup):\n");
    }
    PutModuleTableFull(w);
    for (size_t i = 0; i < count; ++i) {
        PutRawFrame(w, i, frames[i]);
    }
}

// Part 2, not async-signal-safe: dladdr may take the loader lock (bounded by
// the watchdog); demangling allocates.
void FormatSymbolizedFrames(Writer& w, const void* const * frames, size_t count, bool demangle) noexcept
{
    w.Put("*** symbolized stacktrace:\n");
    for (size_t i = 0; i < count; ++i) {
        PutFrame(w, i, frames[i], true, demangle);
    }
}

// Ends a report buffer in the space kept free by kReportReserve: a marker
// when something was cut off, then, with `trailer`, the end line.
void PutReportEnd(Writer& w, size_t count, bool trailer) noexcept
{
    w.ReleaseReserve();
    if (w.Truncated()) {
        if (!w.AtLineStart()) {
            w.PutChar('\n');
        }
        w.Put("*** IBMW crash: report truncated\n");
    }
    if (!trailer) {
        return;
    }
    w.Put("*** end of stacktrace (");
    w.PutDec(static_cast<long long>(count));
    w.Put(" frames)\n");
}

[[noreturn]] void Terminate(int signo) noexcept
{
    if (g_cfg.reraise) {
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(signo, &dfl, nullptr);
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, signo);
        pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
        // Only returns if the signal could not be delivered; _exit() below covers that.
        static_cast<void>(raise(signo));
    }
    _exit(128 + signo);
}

// SIGALRM handler armed by the reporting thread: a report that hangs (for
// example malloc deadlocking in the callback after heap corruption, or a
// lock held by a thread parked in HandleSignal) still ends the process with
// the original signal.
// SIGALRM goes to the process and may land on any thread that does not
// block it. The first expiry re-arms a one-second alarm, then, on another
// thread, hands the signal to the reporting thread (ArmWatchdog() unblocked
// it there) so that it runs between two of that thread's instructions and
// never in the middle of ResumeAtCaller() / RestoreInterruptedContext().
// That thread (or the first expiry, if it lands there) writes "report timed
// out" and ends the process. If that does not happen within the second (the
// reporting thread blocks SIGALRM, e.g. in the callback or in a nested
// fault, or the write blocks on a full pipe), the next expiry ends the
// process on whichever thread it lands; it writes only a short note, and
// only to a socket, where MSG_DONTWAIT makes it one attempt that cannot
// block (a pipe or a terminal could, and their flags are not changed). Then the
// faulting pc/sp are put back from that thread too: by then the reporting
// thread is not moving them (the walk runs with SIGALRM unblocked, so the
// handed-over signal would have run there), and putting them back twice is
// harmless. The core dump then shows that thread as the one that died.
// SA_NODEFER (ArmWatchdog) lets the next expiry interrupt a write that
// blocks inside this handler.
std::atomic<int> g_watchdog_fires{0};
std::atomic<bool> g_watchdog_handed_over{false};
static_assert(std::atomic<int>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

bool HandOverWatchdog(long reporter) noexcept
{
#if defined(SYS_tgkill)
    return syscall(SYS_tgkill, static_cast<long>(getpid()), reporter, SIGALRM) == 0;
#else
    (void)reporter;
    if (!g_handling_thread_set.load(std::memory_order_acquire)) {
        return false;
    }
    return pthread_kill(g_handling_thread, SIGALRM) == 0;
#endif
}

void HandleWatchdog(int)
{
    const long reporter = g_handling_tid.load();
    const bool onReporter = reporter != 0 && reporter == CurrentTid();
    const int fires = g_watchdog_fires.fetch_add(1);
    bool writeMessage = false;
    if (fires == 0) {
        alarm(1);
        if (reporter != 0 && !onReporter) {
            // Set before the hand-over: the reporting thread may run the signal
            // before tgkill returns here.
            g_watchdog_handed_over.store(true);
            if (HandOverWatchdog(reporter)) {
                return;
            }
            g_watchdog_handed_over.store(false);
        }
        writeMessage = true;
    } else if (fires == 1 && onReporter && g_watchdog_handed_over.load()) {
        writeMessage = true; // the handed-over signal; the re-armed alarm still runs
    }
    if (writeMessage && g_cfg.output_fd >= 0) {
        static const char kMsg[] = "*** IBMW crash: report timed out\n";
        WriteAll(g_cfg.output_fd, kMsg, sizeof(kMsg) - 1);
    } else if (!writeMessage && g_cfg.output_fd >= 0) {
        // Last resort: one attempt, only on a socket (ENOTSOCK otherwise).
        static const char kForced[] = "\n*** IBMW crash: report timed out, ended by the watchdog's last resort\n";
#if defined(MSG_NOSIGNAL)
        constexpr int kSendFlags = MSG_DONTWAIT | MSG_NOSIGNAL;
#else
        constexpr int kSendFlags = MSG_DONTWAIT;
#endif
        const ssize_t sent = send(g_cfg.output_fd, kForced, sizeof(kForced) - 1, kSendFlags);
        (void)sent;
    }
    // The walk may still be running from the caller (see ResumeAtCaller): put
    // the faulting registers back for the core dump, as the other ways out do.
    RestoreInterruptedContext();
    Terminate(g_handling_signo);
}

void ArmWatchdog(unsigned seconds) noexcept
{
    if (seconds == 0) {
        return;
    }
    struct sigaction action {};
    action.sa_handler = &HandleWatchdog;
    sigemptyset(&action.sa_mask);
    // SA_RESTART: a thread the alarm lands on only hands it over and returns;
    // its blocking system call goes on instead of failing with EINTR.
    action.sa_flags = SA_ONSTACK | SA_RESTART | SA_NODEFER;
    if (sigaction(SIGALRM, &action, nullptr) != 0) {
        return;
    }
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
    alarm(seconds);
}

// Crashed again inside the handler (on the reporting thread): say where the
// report stopped (the header is already out), then end the process as the
// original signal would have, honouring reraise (false: _exit(128 + original
// signal)).
[[noreturn]] void ReportNestedFault(int signo) noexcept
{
    const char* msg = nullptr;
    switch (g_stage) {
        case kStageCaller:
            msg = "*** IBMW crash: reading the caller address faulted\n";
            break;
        case kStageCapture:
            msg = "*** IBMW crash: stack capture faulted, no stacktrace\n";
            break;
        case kStageRaw:
            msg = "*** IBMW crash: writing the raw stacktrace faulted\n";
            break;
        case kStageSymbolize:
            msg = "*** IBMW crash: symbol lookup faulted\n";
            break;
        case kStageCallback:
            msg = "*** IBMW crash: report callback faulted\n";
            break;
        default:
            break;
    }
    if (msg != nullptr && g_cfg.output_fd >= 0) {
        WriteAll(g_cfg.output_fd, msg, std::strlen(msg));
    }
    // The fault may have hit while the context was moved to the caller.
    RestoreInterruptedContext();
    Terminate(g_handling_signo != 0 ? static_cast<int>(g_handling_signo) : signo);
}

// Drops the handler's own frames from g_frames[0, count): the stack starts at
// the interrupted pc (`walkPc`, the caller when the context was moved
// there). If the unwinder could not cross the signal frame, walk_pc is
// prepended instead; a moved context gets the faulting `pc` prepended as
// frame #00. Returns the first frame; `count` is updated.
void** TrimHandlerFrames(size_t& count, void* walkPc, void* pc, bool unwindFromCaller) noexcept
{
    void** frames = g_frames;
    if (walkPc == nullptr) {
        return frames;
    }
    size_t start = count;
    for (size_t i = 0; i < count; ++i) {
        if (g_frames[i] == walkPc) {
            start = i;
            break;
        }
    }
    if (start < count) {
        frames += start;
        count -= start;
    } else {
        if (count == g_cfg.max_frames && count > 0) {
            --count;
        }
        std::copy_backward(g_frames, g_frames + count, g_frames + count + 1);
        g_frames[0] = walkPc;
        ++count;
    }
    if (unwindFromCaller) {
        if (frames == g_frames) {
            if (count == g_cfg.max_frames && count > 0) {
                --count;
            }
            std::copy_backward(g_frames, g_frames + count, g_frames + count + 1);
        } else {
            --frames;
        }
        frames[0] = pc;
        if (count < g_cfg.max_frames) {
            ++count;
        }
    }
    return frames;
}

// The stack parts on output_fd. The raw part is written before any symbol
// lookup: if dladdr blocks (loader lock held by a thread inside dlopen), the
// watchdog still finds the header and the raw frames there.
void WriteFdReport(void* const * frames, size_t count) noexcept
{
    if (g_cfg.output_fd < 0) {
        return;
    }
    {
        Writer w(g_report, sizeof(g_report), kReportReserve);
        FormatRawFrames(w, frames, count, g_cfg.symbolize);
        PutReportEnd(w, count, !g_cfg.symbolize);
        WriteAll(g_cfg.output_fd, g_report, w.Len());
    }
    if (g_cfg.symbolize) {
        g_stage = kStageSymbolize;
        Writer w(g_report, sizeof(g_report), kReportReserve);
        FormatSymbolizedFrames(w, frames, count, false);
        PutReportEnd(w, count, true);
        WriteAll(g_cfg.output_fd, g_report, w.Len());
    }
}

// Builds the whole report again for the callback (demangled) and calls it.
// Building it runs dladdr and __cxa_demangle again: a fault there is a symbol
// lookup fault, not a callback fault.
void RunCallback(int signo, const siginfo_t* info, void* pc, void* caller, long tid, void* const * frames, size_t count)
{
    if (g_cfg.report_callback == nullptr) {
        return;
    }
    g_stage = kStageRaw;
    Writer w(g_report, sizeof(g_report), kReportReserve);
    PutHeader(w, signo, info, pc, tid);
    PutCaller(w, caller);
    FormatRawFrames(w, frames, count, g_cfg.symbolize);
    if (g_cfg.symbolize) {
        g_stage = kStageSymbolize;
        FormatSymbolizedFrames(w, frames, count, true);
    }
    PutReportEnd(w, count, true);
    g_stage = kStageCallback;
    g_cfg.report_callback(g_report, w.Len(), g_cfg.report_user_data);
}

// Unblocks the synchronous signals on the calling thread; async-signal-safe.
void UnblockSyncSignals()
{
    sigset_t syncSignals;
    sigemptyset(&syncSignals);
    for (int syncSig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGTRAP}) {
        sigaddset(&syncSignals, syncSig);
    }
    pthread_sigmask(SIG_UNBLOCK, &syncSignals, nullptr);
}

void HandleSignal(int signo, siginfo_t* info, void* rawCtx)
{
    // A fault inside the handler must re-enter it (see below). Install() keeps
    // the synchronous signals out of sa_mask and sets SA_NODEFER, but a layer
    // in between may not (TSAN's signal emulation runs this handler with the
    // signal blocked): a blocked synchronous signal kills the process with the
    // second signal. SIGABRT counts as synchronous here: musl's abort() does not
    // unblock it, it resets the handler and ends the process with SIGABRT.
    // pthread_sigmask is async-signal-safe.
    UnblockSyncSignals();
    const long tid = CurrentTid();
    long expected = 0;
    if (!g_handling_tid.compare_exchange_strong(expected, tid)) {
        if (expected == tid) {
            ReportNestedFault(signo);
        }
        // Another thread is reporting and will terminate the process.
        for (;;) {
            pause();
        }
    }

#if !defined(SYS_tgkill)
    g_handling_thread = pthread_self();
    g_handling_thread_set.store(true, std::memory_order_release);
#endif
    g_handling_signo = signo;
    ArmWatchdog(g_cfg.report_timeout_sec);

    void* const pc = PcFromContext(rawCtx);

    // Header first, before anything reads the interrupted stack: if reading
    // it, the unwinder or the symbol lookup faults or hangs, signal, fault
    // address and pc are already on output_fd.
    if (g_cfg.output_fd >= 0) {
        Writer w(g_report, sizeof(g_report));
        PutHeader(w, signo, info, pc, tid);
        WriteAll(g_cfg.output_fd, g_report, w.Len());
    }

    // The fault is the instruction fetch at pc itself (a call through a null
    // or wild function pointer, a jump into data): pc is not code, so the
    // caller names the culprit and the unwinder must start from there (it
    // cannot walk from a pc that is not code). Decided from the fault only,
    // not from the module table: a module loaded after the last refresh is
    // missing from it, and data inside a module is in it.
    void* caller = nullptr;
    bool unwindFromCaller = false;
    if (signo == SIGSEGV && HasFaultAddress(signo, info) && info->si_addr == pc) {
        g_stage = kStageCaller;
        caller = CallerFromContext(rawCtx);
        if (g_cfg.output_fd >= 0) {
            Writer w(g_report, sizeof(g_report));
            PutCaller(w, caller);
            WriteAll(g_cfg.output_fd, g_report, w.Len());
        }
        unwindFromCaller = ResumeAtCaller(rawCtx, caller);
    }

    g_stage = kStageCapture;
    size_t count = CaptureStack(g_frames, g_cfg.max_frames, 0);
    RestoreInterruptedContext();
    g_stage = kStageRaw;

    void** const frames = TrimHandlerFrames(count, unwindFromCaller ? caller : pc, pc, unwindFromCaller);
    WriteFdReport(frames, count);
    RunCallback(signo, info, pc, caller, tid, frames, count);

    Terminate(signo);
}

bool SetupAltStack(size_t size)
{
    if (size == 0) {
        // Disable the alternate stack a previous Install() set up for this
        // thread; one installed by someone else is left alone. The memory is
        // kept (see g_alt_stack): another thread may still use it.
        stack_t current;
        if (g_alt_stack == nullptr || sigaltstack(nullptr, &current) != 0) {
            return true;
        }
        if (current.ss_sp != g_alt_stack || (current.ss_flags & SS_DISABLE) != 0) {
            return true;
        }
        if ((current.ss_flags & SS_ONSTACK) != 0) {
            return false; // running on it
        }
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        return sigaltstack(&off, nullptr) == 0;
    }
    if (g_alt_stack == nullptr || g_alt_stack_size < size) {
        // A previous, smaller stack is intentionally leaked; see g_alt_stack.
        char* mem = static_cast<char*>(std::malloc(size));
        if (mem == nullptr) {
            return false;
        }
        g_alt_stack = mem;
        g_alt_stack_size = size;
    }
    stack_t ss;
    ss.ss_sp = g_alt_stack;
    ss.ss_size = g_alt_stack_size;
    ss.ss_flags = 0;
    return sigaltstack(&ss, nullptr) == 0;
}

#if !defined(__APPLE__)
struct ModuleScan {
    ModuleEntry* table;
    size_t count;
    size_t dropped;
    const char* exe_name;
};

int AddModule(struct dl_phdr_info* info, size_t, void* arg)
{
    auto* scan = static_cast<ModuleScan*>(arg);
    uintptr_t lo = UINTPTR_MAX;
    uintptr_t hi = 0;
    for (size_t i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        const uintptr_t b = static_cast<uintptr_t>(info->dlpi_addr + ph.p_vaddr);
        const uintptr_t e = b + static_cast<uintptr_t>(ph.p_memsz);
        if (b < lo) {
            lo = b;
        }
        if (e > hi) {
            hi = e;
        }
    }
    if (lo >= hi) {
        return 0;
    }
    if (scan->count >= kMaxModules) {
        ++scan->dropped; // keep counting for the "module table full" marker
        return 0;
    }
    ModuleEntry& m = scan->table[scan->count++];
    m.begin = lo;
    m.end = hi;
    m.base = static_cast<uintptr_t>(info->dlpi_addr);
    const char* name = info->dlpi_name;
    // The main program has an empty name.
    if (name == nullptr || name[0] == '\0') {
        name = scan->exe_name;
    }
    CopyTail(m.name, sizeof(m.name), name);
    return 0;
}
#endif

// Records the loaded modules (see g_modules). Called by Install() and
// RefreshModules(), outside signal context.
void RefreshModuleTable() noexcept
{
#if !defined(__APPLE__)
    const int next = g_module_active.load(std::memory_order_relaxed) == 0 ? 1 : 0;
    char exe[kModuleNameSize] = "<main>";
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n > 0) {
        path[n] = '\0';
        CopyTail(exe, sizeof(exe), path);
    }
    // Odd while a table is being rewritten; a report that saw another value
    // before reading its entry discards it (CopyModule).
    g_module_seq.fetch_add(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    ModuleScan scan{g_modules[next], 0, 0, exe};
    dl_iterate_phdr(&AddModule, &scan);
    g_module_count[next] = scan.count;
    g_module_dropped[next] = scan.dropped;
    g_module_active.store(next, std::memory_order_release);
    g_module_seq.fetch_add(1, std::memory_order_release);
#endif
}

void UninstallLocked() noexcept
{
    // Reverse order, so the oldest saved action wins if a signal ever appears
    // twice. A handler that someone else installed after us is left alone
    // (restoring ours-before-it would silently remove theirs).
    for (size_t i = g_saved_count; i-- > 0;) {
        struct sigaction current {};
        const bool ours = sigaction(g_saved[i].signo, nullptr, &current) == 0 && (current.sa_flags & SA_SIGINFO) != 0 &&
                          current.sa_sigaction == &HandleSignal;
        if (ours) {
            sigaction(g_saved[i].signo, &g_saved[i].action, nullptr);
        }
    }
    g_saved_count = 0;
    g_installed.store(false);
}

// Whether a handler for `sig` is already installed (and its old action saved).
bool IsSaved(int sig)
{
    bool duplicate = false;
    for (size_t i = 0; i < g_saved_count; ++i) {
        duplicate = duplicate || g_saved[i].signo == sig;
    }
    return duplicate;
}

// The action that routes `sig` to HandleSignal.
struct sigaction HandlerAction(int sig)
{
    struct sigaction action {};
    // No SA_RESETHAND: a second thread faulting while the first one reports
    // must reach HandleSignal (and wait) instead of the default action.
    // Terminate() restores SIG_DFL itself.
    action.sa_flags = static_cast<int>(SA_SIGINFO | SA_ONSTACK | SA_NODEFER);
    // Block asynchronous signals while reporting, but never the synchronous
    // ones: a fault raised while it is blocked (e.g. SIGFPE inside the
    // callback) makes the kernel kill the process with that signal, losing
    // the original one. Unblocked, it re-enters HandleSignal, which ends the
    // process as the original signal. abort() in the callback is the same.
    sigfillset(&action.sa_mask);
    sigdelset(&action.sa_mask, sig);
    for (int syncSig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGTRAP}) {
        sigdelset(&action.sa_mask, syncSig);
    }
    action.sa_sigaction = &HandleSignal;
    return action;
}

} // namespace

std::vector<int> DefaultSignals()
{
    return {SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGQUIT, SIGSEGV, SIGSYS, SIGTRAP, SIGXCPU, SIGXFSZ};
}

size_t CaptureStack(void** frames, size_t maxFrames, size_t skip) noexcept
{
    if (frames == nullptr || maxFrames == 0) {
        return 0;
    }
    // +1 skips CaptureStack itself.
    UnwindState st{frames, maxFrames, skip + 1, 0};
    _Unwind_Backtrace(&UnwindCallback, &st);
    return st.count;
}

bool Install(const Options& options)
{
    std::lock_guard<std::mutex> lock(g_install_mu);
    if (g_installed.load()) {
        UninstallLocked();
    }

    g_cfg.output_fd = options.output_fd;
    g_cfg.max_frames = options.max_frames < kMaxFrames ? options.max_frames : kMaxFrames;
    g_cfg.symbolize = options.symbolize;
    g_cfg.report_callback = options.report_callback;
    g_cfg.report_user_data = options.report_user_data;
    g_cfg.reraise = options.reraise;
    g_cfg.report_timeout_sec = options.report_timeout_sec;
    g_handling_tid.store(0);
    g_stage = kStageNone;
    g_moved_uctx.store(nullptr);

    // Resolve the PLT slots and unwinder caches of _Unwind_Backtrace and dladdr
    // now, so their first use does not happen in signal context.
    void* warm[4];
    (void)CaptureStack(warm, 4);
    if (g_cfg.symbolize) {
        Dl_info info;
        (void)dladdr(reinterpret_cast<void*>(&HandleSignal), &info);
    }

    RefreshModuleTable();

    bool ok = SetupAltStack(options.alt_stack_size);

    for (int sig : options.signals) {
        if (IsSaved(sig)) {
            continue;
        }
        if (g_saved_count >= kMaxSignals) {
            ok = false;
            break;
        }
        struct sigaction action = HandlerAction(sig);

        SavedAction saved{};
        saved.signo = sig;
        if (sigaction(sig, &action, &saved.action) < 0) {
            ok = false;
            continue;
        }
        g_saved[g_saved_count++] = saved;
    }

    g_installed.store(g_saved_count > 0);
    return ok;
}

void Uninstall() noexcept
{
    std::lock_guard<std::mutex> lock(g_install_mu);
    UninstallLocked();
}

bool IsInstalled() noexcept
{
    return g_installed.load();
}

void RefreshModules() noexcept
{
    std::lock_guard<std::mutex> lock(g_install_mu);
    RefreshModuleTable();
}

} // namespace ibmw::selfdev::crash
