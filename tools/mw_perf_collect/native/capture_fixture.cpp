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

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <poll.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef IBMW_VALID_TRACE_FIXTURE
#define IBMW_VALID_TRACE_FIXTURE ""
#endif

namespace {

// /proc/<pid>/stat: fields after "comm) " start at field 3; starttime is field 22.
constexpr size_t PROC_STAT_COMM_SUFFIX_CHARS = 2;
constexpr int PROC_STAT_FIRST_FIELD = 3;
constexpr int PROC_STAT_START_TIME_FIELD = 22;
constexpr int DECIMAL_BASE = 10;
constexpr int CONTROL_REPLY_TIMEOUT_MS = 5000;
constexpr unsigned LONG_LIVED_CHILD_SECONDS = 30;
constexpr unsigned SHORT_SLEEP_SECONDS = 2;
constexpr useconds_t DELAYED_READY_US = 100000;
constexpr useconds_t MUTATION_WINDOW_US = 200000;
constexpr useconds_t DESCENDANT_SETTLE_US = 200000;
constexpr useconds_t ESCAPED_DESCENDANT_SETTLE_US = 100000;
constexpr mode_t OWNER_READ_WRITE_MODE = 0600;
constexpr mode_t WORLD_WRITABLE_MODE = 0666;
constexpr int METACHAR_ARGC = 3;
// Distinct exit codes tell the acceptance test which fixture step failed.
constexpr int EXIT_NONZERO_MODE = 7;
constexpr int EXIT_BAD_METACHAR_ARGS = 8;
constexpr int EXIT_UNKNOWN_MODE = 9;
constexpr int EXIT_FILE_OPERATION_FAILED = 10;
constexpr int EXIT_UNEXPECTED_FDS = 11;
constexpr int EXIT_EXEC_FAILED = 12;
constexpr int EXIT_SETSID_FAILED = 13;
constexpr int EXIT_V2_READY_FAILED = 14;
constexpr int EXIT_V2_COMPLETION_FAILED = 15;
constexpr int EXIT_V2_GATE_ENV_FAILED = 16;
constexpr int EXIT_DESCENDANT_SEND_FAILED = 17;
constexpr int EXIT_DESCENDANT_READY_FAILED = 18;
constexpr int EXIT_DESCENDANT_COMPLETION_READY_FAILED = 19;
constexpr int EXIT_DESCENDANT_COMPLETION_FAILED = 20;
constexpr int EXIT_DELAYED_READY_FAILED = 21;
constexpr int EXIT_RETAINED_READY_FAILED = 22;
constexpr int EXIT_RETAINED_COMPLETION_FAILED = 23;
constexpr int EXIT_ZERO_PACKET_READY_FAILED = 24;
constexpr int EXIT_ZERO_PACKET_COMPLETION_FAILED = 25;
constexpr int EXIT_SIGNAL_SETUP_FAILED = 26;

int TraceDirectoryFd()
{
    const char* value = getenv("MW_PERF_COMM_TRACE_DIR_FD");
    return value == nullptr ? -1 : atoi(value);
}

bool Put(const char* name, const char* value, mode_t mode = OWNER_READ_WRITE_MODE)
{
    const int fd = openat(TraceDirectoryFd(), name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
    if (fd < 0) {
        return false;
    }
    size_t remaining = strlen(value);
    while (remaining != 0) {
        const ssize_t count = write(fd, value, remaining);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            close(fd);
            return false;
        }
        value += count;
        remaining -= static_cast<size_t>(count);
    }
    return close(fd) == 0;
}

unsigned long long StartTicks()
{
    std::ifstream file("/proc/self/stat");
    std::string text;
    getline(file, text);
    const size_t rightParenthesis = text.rfind(')');
    std::istringstream fields(text.substr(rightParenthesis + PROC_STAT_COMM_SUFFIX_CHARS));
    std::string value;
    for (int field = PROC_STAT_FIRST_FIELD; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        fields >> value;
        if (field == PROC_STAT_START_TIME_FIELD) {
            return strtoull(value.c_str(), nullptr, DECIMAL_BASE);
        }
    }
    return 0;
}

int Happy()
{
    const std::string metadata = "{\"producer_pid\":" + std::to_string(getpid()) +
                                 ",\"producer_start_time_ticks\":" + std::to_string(StartTicks()) +
                                 ",\"run_id\":\"run-1\"}\n";
    return Put("ibmw_dds_trace.1.a.meta.json", metadata.c_str()) && Put("ibmw_dds_trace.1.a.00000000.ibct", "trace") &&
                   Put("ibmw_dds_trace.1.a.seal.json", "{}\n")
               ? 0
               : EXIT_FILE_OPERATION_FAILED;
}

int CaptureFd(const char* name)
{
    const char* value = getenv(name);
    return value == nullptr ? -1 : atoi(value);
}

bool V2Gate()
{
    const int control = CaptureFd("MW_PERF_CAPTURE_CONTROL_FD");
    const char marker = 'R';
    if (control < 0 || send(control, &marker, 1, 0) != 1) {
        return false;
    }
    pollfd descriptor{control, POLLIN, 0};
    if (poll(&descriptor, 1, CONTROL_REPLY_TIMEOUT_MS) != 1) {
        return false;
    }
    char grant = 0;
    return recv(control, &grant, 1, 0) == 1 && grant == 'G';
}

bool V2Complete()
{
    const int control = CaptureFd("MW_PERF_CAPTURE_CONTROL_FD");
    const char marker = 'C';
    if (control < 0 || send(control, &marker, 1, 0) != 1) {
        return false;
    }
    pollfd descriptor{control, POLLIN | POLLHUP, 0};
    if (poll(&descriptor, 1, CONTROL_REPLY_TIMEOUT_MS) != 1) {
        return false;
    }
    char evidence = 0;
    const bool granted = recv(control, &evidence, 1, 0) == 1 && evidence == 'E';
    return close(control) == 0 && granted;
}

bool V2CompleteWithImmediateZeroPacket()
{
    const int control = CaptureFd("MW_PERF_CAPTURE_CONTROL_FD");
    const char marker = 'C';
    if (control < 0 || send(control, &marker, 1, 0) != 1) {
        return false;
    }
    pollfd descriptor{control, POLLIN | POLLHUP, 0};
    if (poll(&descriptor, 1, CONTROL_REPLY_TIMEOUT_MS) != 1) {
        return false;
    }
    char evidence = 0;
    if (recv(control, &evidence, 1, 0) != 1 || evidence != 'E') {
        return false;
    }
    if (send(control, nullptr, 0, 0) != 0) {
        return false;
    }
    return close(control) == 0;
}

bool V2CompleteWithRetainedDescendant()
{
    const int control = CaptureFd("MW_PERF_CAPTURE_CONTROL_FD");
    const char marker = 'C';
    if (control < 0 || send(control, &marker, 1, 0) != 1) {
        return false;
    }
    pollfd descriptor{control, POLLIN | POLLHUP, 0};
    if (poll(&descriptor, 1, CONTROL_REPLY_TIMEOUT_MS) != 1) {
        return false;
    }
    char evidence = 0;
    if (recv(control, &evidence, 1, 0) != 1 || evidence != 'E') {
        return false;
    }
    const pid_t child = fork();
    if (child < 0) {
        return false;
    }
    if (child == 0) {
        sleep(LONG_LIVED_CHILD_SECONDS);
        close(control);
        _exit(0);
    }
    return close(control) == 0;
}

bool DescendantMarker(char marker)
{
    const int control = CaptureFd("MW_PERF_CAPTURE_CONTROL_FD");
    const pid_t child = fork();
    if (control < 0 || child < 0) {
        return false;
    }
    if (child == 0) {
        const bool sent = send(control, &marker, 1, 0) == 1;
        close(control);
        _exit(sent ? 0 : EXIT_DESCENDANT_SEND_FAILED);
    }
    int status = 0;
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool OnlyIntendedFds()
{
    DIR* directory = opendir("/proc/self/fd");
    if (directory == nullptr) {
        return false;
    }
    const int scanFd = dirfd(directory);
    bool valid = true;
    while (const dirent* entry = readdir(directory)) {
        char* end = nullptr;
        const long fd = strtol(entry->d_name, &end, DECIMAL_BASE);
        if (end == entry->d_name || *end != '\0') {
            continue;
        }
        if (fd != STDIN_FILENO && fd != STDOUT_FILENO && fd != STDERR_FILENO && fd != TraceDirectoryFd() &&
            fd != scanFd) {
            valid = false;
        }
    }
    return closedir(directory) == 0 && valid;
}

int ModeHappy(int, char**)
{
    return Happy();
}
int ModeV2(int, char**)
{
    if (!V2Gate() || Happy() != 0) {
        return EXIT_V2_READY_FAILED;
    }
    return V2Complete() ? 0 : EXIT_V2_COMPLETION_FAILED;
}
int ModeV2NoCompletion(int, char**)
{
    return V2Gate() && Happy() == 0 ? 0 : EXIT_V2_READY_FAILED;
}
int ModeV2DescendantRetainsControl(int, char**)
{
    if (!V2Gate() || Happy() != 0) {
        return EXIT_RETAINED_READY_FAILED;
    }
    return V2CompleteWithRetainedDescendant() ? 0 : EXIT_RETAINED_COMPLETION_FAILED;
}
int ModeV2ZeroPacketImmediateClose(int, char**)
{
    if (!V2Gate() || Happy() != 0) {
        return EXIT_ZERO_PACKET_READY_FAILED;
    }
    return V2CompleteWithImmediateZeroPacket() ? 0 : EXIT_ZERO_PACKET_COMPLETION_FAILED;
}
int ModeV2DescendantReady(int, char**)
{
    return DescendantMarker('R') ? 0 : EXIT_DESCENDANT_READY_FAILED;
}
int ModeV2DescendantCompletion(int, char**)
{
    if (!V2Gate() || Happy() != 0) {
        return EXIT_DESCENDANT_COMPLETION_READY_FAILED;
    }
    return DescendantMarker('C') ? 0 : EXIT_DESCENDANT_COMPLETION_FAILED;
}
int ModeV2DelayedReady(int, char**)
{
    usleep(DELAYED_READY_US);
    return V2Gate() ? 0 : EXIT_DELAYED_READY_FAILED;
}
int ModeV2ValidTrace(int, char**)
{
    if (!V2Gate() || setenv("MW_PERF_CAPTURE_GATE_COMPLETE", "1", 1) != 0) {
        return EXIT_V2_GATE_ENV_FAILED;
    }
    execl("/usr/bin/python3", "python3", IBMW_VALID_TRACE_FIXTURE, static_cast<char*>(nullptr));
    return EXIT_EXEC_FAILED;
}
int ModeValidTrace(int, char**)
{
    execl("/usr/bin/python3", "python3", IBMW_VALID_TRACE_FIXTURE, static_cast<char*>(nullptr));
    return EXIT_EXEC_FAILED;
}
int ModeInvalidJson(int, char**)
{
    return Put("ibmw_dds_trace.1.a.meta.json", "{not json\n") && Put("ibmw_dds_trace.1.a.00000000.ibct", "trace") &&
                   Put("ibmw_dds_trace.1.a.seal.json", "{}\n")
               ? 0
               : EXIT_FILE_OPERATION_FAILED;
}
int ModeFdCheck(int, char**)
{
    return OnlyIntendedFds() ? Happy() : EXIT_UNEXPECTED_FDS;
}
int ModeNonzero(int, char**)
{
    return EXIT_NONZERO_MODE;
}
int ModeSleep(int, char**)
{
    sleep(SHORT_SLEEP_SECONDS);
    return 0;
}
int ModeIgnore(int, char**)
{
    if (signal(SIGTERM, SIG_IGN) == SIG_ERR) {
        return EXIT_SIGNAL_SETUP_FAILED;
    }
    sleep(SHORT_SLEEP_SECONDS);
    return 0;
}
int ModeSymlink(int, char**)
{
    return symlinkat("/etc/passwd", TraceDirectoryFd(), "ibmw_dds_trace.1.a.meta.json") == 0
               ? 0
               : EXIT_FILE_OPERATION_FAILED;
}
int ModeHardlink(int, char**)
{
    if (!Put("ibmw_dds_trace.1.a.meta.json", "x")) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    return linkat(TraceDirectoryFd(), "ibmw_dds_trace.1.a.meta.json", TraceDirectoryFd(),
                  "ibmw_dds_trace.1.b.meta.json", 0) == 0
               ? 0
               : EXIT_FILE_OPERATION_FAILED;
}
int ModeFifo(int, char**)
{
    return mkfifoat(TraceDirectoryFd(), "ibmw_dds_trace.1.a.00000000.ibct", OWNER_READ_WRITE_MODE) == 0
               ? 0
               : EXIT_FILE_OPERATION_FAILED;
}
int ModePart(int, char**)
{
    return Put("ibmw_dds_trace.1.a.meta.json.part", "x") ? 0 : EXIT_FILE_OPERATION_FAILED;
}
int ModeUnknown(int, char**)
{
    return Put("bad.txt", "x") ? 0 : EXIT_FILE_OPERATION_FAILED;
}
int ModeWritable(int, char**)
{
    return Put("ibmw_dds_trace.1.a.meta.json", "x", WORLD_WRITABLE_MODE) ? 0 : EXIT_FILE_OPERATION_FAILED;
}
int ModeOversize(int, char**)
{
    const int fd = openat(TraceDirectoryFd(), "ibmw_dds_trace.1.a.00000000.ibct",
                          O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, OWNER_READ_WRITE_MODE);
    if (fd < 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    const bool ok = ftruncate(fd, 129LL * 1024 * 1024) == 0;
    return close(fd) == 0 && ok ? 0 : EXIT_FILE_OPERATION_FAILED;
}
int ModeMutable(int, char**)
{
    const int fd = openat(TraceDirectoryFd(), "ibmw_dds_trace.1.a.00000000.ibct",
                          O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, OWNER_READ_WRITE_MODE);
    if (fd < 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    const std::string block(1024 * 1024, 'a');
    const bool ok = write(fd, block.data(), block.size()) == static_cast<ssize_t>(block.size());
    if (close(fd) != 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    usleep(MUTATION_WINDOW_US);
    return ok ? 0 : EXIT_FILE_OPERATION_FAILED;
}
int ModeMetachar(int argc, char** argv)
{
    if (argc != METACHAR_ARGC || std::string(argv[2]) != "$(touch /tmp/mw_perf_shell_was_run); x") {
        return EXIT_BAD_METACHAR_ARGS;
    }
    return Happy();
}
int ModeStdio(int, char**)
{
    const char stdoutMessage[] = "child-stdout-must-not-enter-protocol\n";
    const char stderrMessage[] = "child-stderr-must-not-enter-protocol\n";
    char input = 0;
    if (write(STDOUT_FILENO, stdoutMessage, sizeof(stdoutMessage) - 1) < 0 ||
        write(STDERR_FILENO, stderrMessage, sizeof(stderrMessage) - 1) < 0 || read(STDIN_FILENO, &input, 1) != 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    return Happy();
}
int ModeDescendant(int, char**)
{
    const pid_t child = fork();
    if (child < 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    if (child == 0) {
        sleep(SHORT_SLEEP_SECONDS);
        _exit(0);
    }
    usleep(DESCENDANT_SETTLE_US);
    return 0;
}
int ModeEscapedDescendant(int, char**)
{
    const pid_t child = fork();
    if (child < 0) {
        return EXIT_FILE_OPERATION_FAILED;
    }
    if (child == 0) {
        if (setsid() < 0) {
            _exit(EXIT_SETSID_FAILED);
        }
        if (signal(SIGTERM, SIG_IGN) == SIG_ERR) {
            _exit(EXIT_SIGNAL_SETUP_FAILED);
        }
        sleep(LONG_LIVED_CHILD_SECONDS);
        _exit(0);
    }
    usleep(ESCAPED_DESCENDANT_SETTLE_US);
    return 0;
}

struct Mode {
    std::string_view name;
    int (*run)(int argc, char** argv);
};
constexpr std::array<Mode, 28> MODES{{{"happy", ModeHappy},
                                      {"v2", ModeV2},
                                      {"v2-no-completion", ModeV2NoCompletion},
                                      {"v2-descendant-retains-control", ModeV2DescendantRetainsControl},
                                      {"v2-zero-packet-immediate-close", ModeV2ZeroPacketImmediateClose},
                                      {"v2-descendant-ready", ModeV2DescendantReady},
                                      {"v2-descendant-completion", ModeV2DescendantCompletion},
                                      {"v2-delayed-ready", ModeV2DelayedReady},
                                      {"v2-valid-trace", ModeV2ValidTrace},
                                      {"v2-exec-after-g", ModeV2ValidTrace},
                                      {"valid-trace", ModeValidTrace},
                                      {"invalid-json", ModeInvalidJson},
                                      {"fd-check", ModeFdCheck},
                                      {"nonzero", ModeNonzero},
                                      {"sleep", ModeSleep},
                                      {"ignore", ModeIgnore},
                                      {"symlink", ModeSymlink},
                                      {"hardlink", ModeHardlink},
                                      {"fifo", ModeFifo},
                                      {"part", ModePart},
                                      {"unknown", ModeUnknown},
                                      {"writable", ModeWritable},
                                      {"oversize", ModeOversize},
                                      {"mutable", ModeMutable},
                                      {"metachar", ModeMetachar},
                                      {"stdio", ModeStdio},
                                      {"descendant", ModeDescendant},
                                      {"escaped-descendant", ModeEscapedDescendant}}};

} // namespace

int main(int argc, char** argv)
{
    const std::string mode = argc > 1 ? argv[1] : "happy";
    for (const auto& entry : MODES) {
        if (mode == entry.name) {
            return entry.run(argc, argv);
        }
    }
    return EXIT_UNKNOWN_MODE;
}
