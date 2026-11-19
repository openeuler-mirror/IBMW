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

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include "engine/engine.h"
#include "engine/core_types.h"
#include "cli_provider_loader.h"
#include "cli/command.h"

using namespace ibmw::runtime::core;

namespace {

// SIGINT/SIGTERM only write the signal number to a self-pipe (async-signal
// safe). A watcher thread turns that into Engine::Shutdown() (logging,
// promises, full teardown on a second signal), so it never runs in
// async-signal context. No signal mask is changed, so threads created earlier
// and child processes keep the default signal behaviour.
std::mutex g_core_mutex;
Engine* global_core_ptr = nullptr;
int g_signal_pipe[2] = {-1, -1};

class ScopedSignalCore {
public:
    explicit ScopedSignalCore(Engine* core) { Set(core); }
    ~ScopedSignalCore() { Set(nullptr); } // also on exception unwind
    ScopedSignalCore(const ScopedSignalCore&) = delete;
    ScopedSignalCore& operator=(const ScopedSignalCore&) = delete;

private:
    static void Set(Engine* core)
    {
        std::lock_guard<std::mutex> lck(g_core_mutex);
        global_core_ptr = core;
    }
};

void OnShutdownSignal(int sig)
{
    const int savedErrno = errno;
    const unsigned char byte = static_cast<unsigned char>(sig);
    // Non-blocking: if the pipe is full a shutdown request is already pending.
    [[maybe_unused]] auto ret = write(g_signal_pipe[1], &byte, 1);
    errno = savedErrno;
}

// No engine (yet / anymore): die from the signal like the default disposition
// would, so the parent sees WIFSIGNALED. The results of the calls below are
// not checked: if any of them fails, the _exit() at the end still terminates
// with the shell's 128 + signal convention.
[[noreturn]] void DieFromSignal(int sig)
{
    static_cast<void>(std::signal(sig, SIG_DFL));
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
    static_cast<void>(raise(sig));
    _exit(128 + sig);
}

// Reads the signal numbers written by OnShutdownSignal and shuts the running core down.
void SignalThreadLoop()
{
    while (true) {
        unsigned char byte = 0;
        const ssize_t n = read(g_signal_pipe[0], &byte, 1);
        if (n != 1) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return;
        }
        std::lock_guard<std::mutex> lck(g_core_mutex);
        if (global_core_ptr == nullptr) {
            DieFromSignal(byte);
        }
        global_core_ptr->Shutdown();
    }
}

bool StartSignalThread()
{
    if (pipe2(g_signal_pipe, O_CLOEXEC) != 0) {
        return false;
    }
    const int flags = fcntl(g_signal_pipe[1], F_GETFL);
    if (flags < 0 || fcntl(g_signal_pipe[1], F_SETFL, flags | O_NONBLOCK) != 0) {
        return false;
    }

    try {
        std::thread(SignalThreadLoop).detach();
    } catch (const std::exception&) {
        return false;
    }

    struct sigaction sa {};
    sa.sa_handler = &OnShutdownSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    return sigaction(SIGINT, &sa, nullptr) == 0 && sigaction(SIGTERM, &sa, nullptr) == 0;
}

// Accepts a whole non-negative number of seconds.
bool ParseDuration(std::string_view text, int32_t& seconds)
{
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, seconds);
    return ec == std::errc() && ptr == end && seconds >= 0;
}

template <typename T>
void DumpToFile(const std::string& path, const T& content)
{
    std::ofstream ofs(path, std::ios::trunc);
    ofs << content;
    ofs.close();
    if (!ofs) {
        throw std::runtime_error("failed to write " + path);
    }
}

// _exit() skips static destructors (see RunRuntimeCommand) and stdio flushing,
// so flush first.
[[noreturn]] void FlushAndExit(int code)
{
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    _exit(code);
}

} // namespace

void PrintVersion()
{
    std::cout << "ibmw " << util::GetIbmwVersion() << std::endl;
}

int RunRuntimeCommand(const ibmw::cli::Invocation& invocation)
{
    const std::string cfgFilePath = invocation.positional_args.front();

    // Defaults
    const bool registerSignal = !invocation.HasOption("--no-signal");
    int32_t runningDuration = 0;
    bool dumpCfg = invocation.HasOption("--dump-cfg");
    std::string dumpCfgPath = invocation.OptionValue("--dump-cfg", "./dump_cfg.yaml");
    bool dumpReport = invocation.HasOption("--dump-report");
    std::string dumpReportPath = invocation.OptionValue("--dump-report", "./init_report.txt");

    if (!ParseDuration(invocation.OptionValue("--duration", "0"), runningDuration)) {
        std::cerr << "Error: --duration requires a non-negative integer number of seconds.\n";
        return 1;
    }

    if (registerSignal && !StartSignalThread()) {
        std::cerr << "Error: failed to set up SIGINT/SIGTERM handling.\n";
        return 1;
    }

    std::cout << "IBMW v" << util::GetIbmwVersion() << " starting..." << std::endl;

    try {
        Engine core;
        ScopedSignalCore signalCore(&core);

        Engine::Options options;
        options.cfg_file_path = cfgFilePath;

        core.Initialize(options);

        if (dumpCfg) {
            DumpToFile(dumpCfgPath, core.GetConfigSubsystem().GetRootOptionsNode());
        }

        if (dumpReport) {
            DumpToFile(dumpReportPath, core.GenInitializationReport());
        }

        if (runningDuration == 0) {
            core.Start(); // Blocked here
        } else {
            auto fu = core.AsyncStart();
            std::this_thread::sleep_for(std::chrono::seconds(runningDuration));
            core.Shutdown();
            fu.wait();
        }
    } catch (const std::exception& e) {
        std::cerr << "IBMW fatal: " << e.what() << std::endl;
        // Same exit status as the former `return -1`; static destructors are
        // skipped for the reason given below.
        FlushAndExit(255);
    }

    std::cout << "IBMW stopped." << std::endl;

    // Use _exit() to skip C++ static destructors and atexit handlers.
    // ROS2/FastDDS libraries register static objects whose destructors
    // reference already-freed resources, causing "double free or corruption"
    // crashes during normal process teardown. All managed shutdown has already
    // completed above (Engine destructor ran, all modules stopped).
    FlushAndExit(0);
}

namespace {

// Strips a leading "--cli-config <path>" or "--cli-config=<path>" from the command line. Returns false when the
// option is given without a path or without a command.
bool ExtractCliConfigPath(int argc, char** argv, std::filesystem::path& cliConfigPath, int& commandIndex)
{
    constexpr std::string_view cliConfigInlinePrefix = "--cli-config=";
    constexpr int separatePathIndex = 2;
    constexpr int commandIndexAfterSeparatePath = 3;
    constexpr int commandIndexAfterInlinePath = 2;
    commandIndex = 1;
    if (argc > 1 && std::string_view(argv[1]) == "--cli-config") {
        if (argc > separatePathIndex) {
            cliConfigPath = argv[separatePathIndex];
        }
        commandIndex = commandIndexAfterSeparatePath;
    } else if (argc > 1 && std::string_view(argv[1]).starts_with(cliConfigInlinePrefix)) {
        cliConfigPath = std::string_view(argv[1]).substr(cliConfigInlinePrefix.size());
        commandIndex = commandIndexAfterInlinePath;
    }
    return commandIndex == 1 || (!cliConfigPath.empty() && argc > commandIndex);
}

void AddBuiltinCommands(ibmw::cli::Command& app)
{
    app.AddOption("--cli-config", {}, "path", "CLI provider configuration", ibmw::cli::OptionValueMode::kRequired);

    auto& version = app.AddSubcommand("version", "Show version");
    version.AddAlias("--version").AddAlias("-v");
    version.SetHandler([](const ibmw::cli::Invocation&) {
        PrintVersion();
        return 0;
    });

    auto& run = app.AddSubcommand("run", "Start the runtime with a config file");
    run.AddArgument("<config.yaml>", "Runtime YAML configuration");
    run.AddOption("--dump-cfg", {}, "path", "Dump resolved config (default: ./dump_cfg.yaml)",
                  ibmw::cli::OptionValueMode::kOptional);
    run.AddOption("--dump-report", {}, "path", "Dump initialization report (default: ./init_report.txt)",
                  ibmw::cli::OptionValueMode::kOptional);
    run.AddOption("--duration", {}, "seconds", "Run for N seconds (default: 0 = forever)",
                  ibmw::cli::OptionValueMode::kRequired);
    run.AddOption("--no-signal", {}, {}, "Do not register SIGINT/SIGTERM handlers");
    run.SetHandler(RunRuntimeCommand);
}

} // namespace

int RunCli(int argc, char** argv)
{
    // "ibmw --cli-config <path> <command> ..." or "ibmw --cli-config=<path> <command> ...".
    std::filesystem::path cliConfigPath;
    int commandIndex = 1;
    if (!ExtractCliConfigPath(argc, argv, cliConfigPath, commandIndex)) {
        std::cerr << "Error: '--cli-config' requires a path and a command.\n";
        return 1;
    }
    std::vector<char*> arguments{argv[0]};
    for (int index = commandIndex; index < argc; ++index) {
        arguments.push_back(argv[index]);
    }

    ibmw::cli::Command app("ibmw", "High-performance middleware framework for modern robotics.");
    AddBuiltinCommands(app);

    const std::string_view command = arguments.size() > 1 ? arguments[1] : "";
    const bool help = command.empty() || command == "help" || command == "--help" || command == "-h";
    if (!help && !app.HasSubcommand(command)) {
        const auto result =
            RunCliCommandFromProviders(static_cast<int>(arguments.size()) - 1, arguments.data() + 1, cliConfigPath);
        if (result != kCliCommandNotFound) {
            return result;
        }
    }
    const bool versionCommand = command == "version" || command == "--version" || command == "-v";
    if (!help && !versionCommand && !cliConfigPath.empty() && app.HasSubcommand(command)) {
        std::cerr << "Error: '--cli-config' applies only to provider commands.\n";
        return 1;
    }
    return app.Run(static_cast<int>(arguments.size()), arguments.data());
}

#ifndef IBMW_CLI_TEST
int32_t main(int32_t argc, char** argv)
{
    return RunCli(argc, argv);
}
#endif
