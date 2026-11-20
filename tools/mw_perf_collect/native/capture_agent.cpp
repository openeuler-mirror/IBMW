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
#include <array>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/socket.h>
#if !__has_include(<sys/sysmacros.h>)
#error "runtime map identity requires sys/sysmacros.h"
#endif
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <poll.h>
#if !__has_include(<sys/prctl.h>)
#error "descendant_policy=forbid requires sys/prctl.h"
#endif
#include <sys/prctl.h>
#if !defined(PR_SET_CHILD_SUBREAPER) || !defined(PR_SET_PDEATHSIG)
#error "descendant_policy=forbid requires subreaper and parent-death prctl constants"
#endif
#include <thread>
#include <unistd.h>
#include <vector>

#include "capture_request.h"

namespace mw_perf_capture {
namespace {
constexpr size_t kMaxResult = 32768;
constexpr uint64_t kMaxMember = 32ULL * 1024 * 1024;
constexpr uint64_t kMaxArchive = 64ULL * 1024 * 1024;
constexpr size_t kMaxEntries = 4096;
constexpr int HEX_CHARS_PER_BYTE = 2;
constexpr int NONCE_BYTES = 16;
constexpr size_t MAX_TOKEN_CHARS = 32;
constexpr size_t MIN_ABSOLUTE_PATH_CHARS = 2;
constexpr size_t STAGE_SEQUENCE_DIGITS = 8;
// /proc/<pid>/stat: fields after "comm) " start at field 3; ppid is field 4, starttime field 22.
constexpr size_t PROC_STAT_COMM_SUFFIX_CHARS = 2;
constexpr int PROC_STAT_FIRST_FIELD = 3;
constexpr int PROC_STAT_PPID_FIELD = 4;
constexpr int PROC_STAT_START_TIME_FIELD = 22;
constexpr size_t MAPS_PERMISSION_EXEC_INDEX = 2;
constexpr long FALLBACK_OPEN_MAX = 65536;
constexpr long MAX_FDS_TO_CLOSE = 1048576;
constexpr mode_t GROUP_WORLD_WRITE_BITS = 022;
constexpr mode_t GROUP_WORLD_ACCESS_BITS = 077;
constexpr mode_t ANY_EXECUTE_BITS = 0111;
constexpr mode_t PRIVATE_DIRECTORY_MODE = 0700;
// ustar header layout (POSIX.1-1988).
constexpr size_t TAR_BLOCK_SIZE = 512;
constexpr size_t TAR_END_OF_ARCHIVE_BYTES = 2 * TAR_BLOCK_SIZE;
constexpr size_t TAR_NAME_MAX_CHARS = 99;
constexpr size_t TAR_MODE_OFFSET = 100;
constexpr size_t TAR_UID_OFFSET = 108;
constexpr size_t TAR_GID_OFFSET = 116;
constexpr size_t TAR_SIZE_OFFSET = 124;
constexpr size_t TAR_MTIME_OFFSET = 136;
constexpr size_t TAR_CHECKSUM_OFFSET = 148;
constexpr size_t TAR_CHECKSUM_NUL_OFFSET = 154;
constexpr size_t TAR_CHECKSUM_SPACE_OFFSET = 155;
constexpr size_t TAR_TYPEFLAG_OFFSET = 156;
constexpr size_t TAR_MAGIC_OFFSET = 257;
constexpr size_t TAR_MAGIC_LENGTH = 5;
constexpr size_t TAR_VERSION_OFFSET = TAR_MAGIC_OFFSET + TAR_MAGIC_LENGTH + 1;
constexpr size_t TAR_VERSION_LENGTH = 2;
constexpr size_t TAR_SHORT_FIELD_SIZE = 8;
constexpr size_t TAR_LONG_FIELD_SIZE = 12;
constexpr uint64_t TAR_MEMBER_MODE = 0600;
constexpr size_t COPY_BUFFER_BYTES = 65536;
constexpr int EXIT_SETUP_FAILURE = 2;
constexpr int CHILD_EXIT_SETUP_FAILED = 126;
constexpr int CHILD_EXIT_EXEC_FAILED = 127;
constexpr int START_TICKS_ATTEMPTS = 100;
constexpr std::chrono::milliseconds REAP_POLL_INTERVAL(5);
constexpr std::chrono::milliseconds SCAN_SETTLE_DELAY(20);
constexpr unsigned OCTAL_BASE = 8;
volatile sig_atomic_t g_forwarded_signal = 0;

void ForwardSignal(int signalNumber)
{
    g_forwarded_signal = signalNumber;
}
bool ProcStart(pid_t pid, uint64_t* out)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    getline(f, s);
    auto p = s.rfind(')');
    if (!f || p == std::string::npos) {
        return false;
    }
    std::istringstream in(s.substr(p + PROC_STAT_COMM_SUFFIX_CHARS));
    std::string x;
    for (int field = PROC_STAT_FIRST_FIELD; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        if (!(in >> x)) {
            return false;
        }
        if (field == PROC_STAT_START_TIME_FIELD) {
            return ParseU64(x, out);
        }
    }
    return false;
}
bool ReceiveAuthenticatedMarker(int fd, char expected, pid_t pid, uint64_t ticks, std::string* failure)
{
    char marker = 0;
    iovec vector{&marker, sizeof marker};
    std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    ssize_t count = -1;
    do {
        count = recvmsg(fd, &message, 0);
    } while (count < 0 && errno == EINTR);
    if (count != 1 || marker != expected || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
        *failure = "malformed";
        return false;
    }
    const cmsghdr* credentials = CMSG_FIRSTHDR(&message);
    if (credentials == nullptr || credentials->cmsg_level != SOL_SOCKET || credentials->cmsg_type != SCM_CREDENTIALS ||
        credentials->cmsg_len != CMSG_LEN(sizeof(ucred))) {
        *failure = "credentials_missing";
        return false;
    }
    ucred sender{};
    std::copy_n(reinterpret_cast<const unsigned char*>(CMSG_DATA(credentials)), sizeof sender,
                reinterpret_cast<unsigned char*>(&sender));
    uint64_t observedTicks = 0;
    if (sender.pid != pid || !ProcStart(pid, &observedTicks) || observedTicks != ticks) {
        *failure = "sender_identity_mismatch";
        return false;
    }
    return true;
}
int PollUntil(pollfd* descriptor, std::chrono::steady_clock::time_point deadline)
{
    for (;;) {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            return 0;
        }
        const int result = poll(descriptor, 1, static_cast<int>(remaining));
        if (result >= 0 || errno != EINTR) {
            return result;
        }
    }
}
struct ProcessIdentity {
    pid_t pid = -1;
    pid_t ppid = -1;
    uint64_t start = 0;
};
bool ProcIdentity(pid_t pid, ProcessIdentity* out)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    getline(f, s);
    auto p = s.rfind(')');
    if (!f || p == std::string::npos) {
        return false;
    }
    std::istringstream in(s.substr(p + PROC_STAT_COMM_SUFFIX_CHARS));
    std::string value;
    pid_t parent = -1;
    uint64_t start = 0;
    for (int field = PROC_STAT_FIRST_FIELD; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        if (!(in >> value)) {
            return false;
        }
        if (field == PROC_STAT_PPID_FIELD) {
            char* end = nullptr;
            const long parsed = strtol(value.c_str(), &end, 10);
            if (*end || parsed < 0 || parsed > INT_MAX) {
                return false;
            }
            parent = static_cast<pid_t>(parsed);
        }
        if (field == PROC_STAT_START_TIME_FIELD && !ParseU64(value, &start)) {
            return false;
        }
    }
    *out = {pid, parent, start};
    return start != 0;
}
bool DiscoverDescendants(pid_t leader, std::map<pid_t, uint64_t>* known)
{
    DIR* d = opendir("/proc");
    if (!d) {
        return false;
    }
    std::vector<ProcessIdentity> processes;
    while (auto* e = readdir(d)) {
        if (!isdigit(static_cast<unsigned char>(e->d_name[0]))) {
            continue;
        }
        char* end = nullptr;
        const long parsed = strtol(e->d_name, &end, 10);
        ProcessIdentity identity;
        if (*end == '\0' && parsed > 1 && parsed <= INT_MAX && ProcIdentity(static_cast<pid_t>(parsed), &identity)) {
            processes.push_back(identity);
        }
    }
    (void)closedir(d);
    bool changed = true;
    bool descendant = false;
    while (changed) {
        changed = false;
        for (const auto& process : processes) {
            if (process.pid == leader || known->count(process.pid)) {
                continue;
            }
            if (process.ppid == leader || process.ppid == getpid() || known->count(process.ppid)) {
                (*known)[process.pid] = process.start;
                changed = true;
                descendant = true;
            }
        }
    }
    return descendant;
}
bool IdentityAlive(pid_t pid, uint64_t start)
{
    uint64_t actual = 0;
    return pid > 1 && ProcStart(pid, &actual) && actual == start;
}
// leader is only read by the test-hook build.
void SignalIdentities(const std::map<pid_t, uint64_t>& known, int signal, [[maybe_unused]] pid_t leader,
                      std::vector<std::string>* reasons)
{
    for (const auto& [pid, start] : known) {
        if (!IdentityAlive(pid, start)) {
            continue;
        }
#if defined(IBMW_CAPTURE_TEST_HOOKS)
        if (signal == SIGKILL && pid != leader &&
            getenv("IBMW_CAPTURE_INJECT_DESCENDANT_SIGKILL_SURVIVOR") != nullptr) {
            continue;
        }
#endif
        if (kill(pid, signal) != 0 && errno != ESRCH) {
            Reason(reasons, "kill_failed");
        }
    }
}
bool ReapNonblocking(pid_t leader, int* leaderStatus, bool* leaderReaped, bool* adoptedReaped,
                     std::vector<std::string>* reasons)
{
    bool hadChild = false;
    for (;;) {
        int status = 0;
        pid_t child = waitpid(-1, &status, WNOHANG);
        if (child > 0) {
            hadChild = true;
            if (child == leader) {
                *leaderStatus = status;
                *leaderReaped = true;
            } else {
                *adoptedReaped = true;
            }
            continue;
        }
        if (child == 0 || (child < 0 && errno == ECHILD)) {
            return hadChild;
        }
        if (errno == EINTR) {
            continue;
        }
        Reason(reasons, "waitpid_failed");
        return hadChild;
    }
}
bool SignalLeaderGroup(pid_t pid, uint64_t start, int signal, std::vector<std::string>* reasons)
{
#if defined(IBMW_CAPTURE_TEST_HOOKS)
    if (getenv("IBMW_CAPTURE_INJECT_LEADER_IDENTITY_MISMATCH") != nullptr) {
        return false;
    }
#endif
    if (!IdentityAlive(pid, start)) {
        return false;
    }
    if (kill(-pid, signal) == 0 || errno == ESRCH) {
        return true;
    }
    Reason(reasons, "kill_failed");
    return false;
}
bool CloseOtherFds(int keep1, int keep2, int keep3, const std::vector<int>& extras = {})
{
    long maximum = sysconf(_SC_OPEN_MAX);
    if (maximum < 0) {
        maximum = FALLBACK_OPEN_MAX;
    }
    maximum = std::min<long>(maximum, MAX_FDS_TO_CLOSE);
    for (int fd = 3; fd < maximum; ++fd) {
        if (fd == keep1 || fd == keep2 || fd == keep3 || std::find(extras.begin(), extras.end(), fd) != extras.end()) {
            continue;
        }
        if (close(fd) != 0 && errno != EBADF) {
            return false;
        }
    }
    return true;
}
std::string BootId()
{
    std::ifstream f("/proc/sys/kernel/random/boot_id");
    std::string s;
    getline(f, s);
    return s;
}
int OpenAbsolute(const std::string& p, int finalFlags, Deadline deadline = Deadline::max());
bool SameStat(const struct stat& a, const struct stat& b);
std::string ProcLink(pid_t pid, const std::string& name)
{
    char buffer[PATH_MAX + 1]{};
    const ssize_t n = readlink(("/proc/" + std::to_string(pid) + "/" + name).c_str(), buffer, PATH_MAX);
    return n > 0 ? std::string(buffer, static_cast<size_t>(n)) : std::string();
}
// Parses the "major:minor" hexadecimal device field of /proc/<pid>/maps.
bool ParseDevice(const std::string& device, unsigned* majorOut, unsigned* minorOut)
{
    const char* end = device.data() + device.size();
    const auto first = std::from_chars(device.data(), end, *majorOut, HEX_BASE);
    if (first.ec != std::errc{} || first.ptr == end || *first.ptr != ':') {
        return false;
    }
    return std::from_chars(first.ptr + 1, end, *minorOut, HEX_BASE).ec == std::errc{};
}
bool ProcMapsMatch(pid_t pid, const RuntimeImage& image)
{
    std::ifstream file("/proc/" + std::to_string(pid) + "/maps");
    std::string line;
    bool matched = false;
    while (getline(file, line)) {
        std::istringstream fields(line);
        std::string addresses;
        std::string permissions;
        std::string offset;
        std::string device;
        std::string inode;
        std::string path;
        if (!(fields >> addresses >> permissions >> offset >> device >> inode) ||
            permissions.size() <= MAPS_PERMISSION_EXEC_INDEX || permissions[MAPS_PERMISSION_EXEC_INDEX] != 'x') {
            continue;
        }
        getline(fields, path);
        if (!path.empty() && path.front() == ' ') {
            path.erase(0, 1);
        }
        char* end = nullptr;
        errno = 0;
        const uint64_t observedInode = strtoull(inode.c_str(), &end, 10);
        unsigned observedMajor = 0;
        unsigned observedMinor = 0;
        const bool parsedDevice = ParseDevice(device, &observedMajor, &observedMinor);
        if (!path.empty() && !errno && end != inode.c_str() && *end == '\0' && parsedDevice &&
            observedInode == static_cast<uint64_t>(image.identity.st_ino) &&
            observedMajor == major(image.identity.st_dev) && observedMinor == minor(image.identity.st_dev)) {
            matched = true;
        }
    }
    return matched;
}
bool ProcExeMatch(pid_t pid, const RuntimeImage& image)
{
    struct stat observed {};
    return ProcLink(pid, "exe") == image.path &&
           stat(("/proc/" + std::to_string(pid) + "/exe").c_str(), &observed) == 0 &&
           SameStat(observed, image.identity);
}
bool HashDeclaredImage(const RuntimeImage& image, std::string* actual, Deadline deadline = Deadline::max())
{
    const int fd = image.fd >= 0 ? image.fd : OpenAbsolute(image.path, O_RDONLY | O_CLOEXEC, deadline);
    if (fd < 0 || lseek(fd, 0, SEEK_SET) < 0) {
        return false;
    }
    bool ok = false;
    *actual = HashFd(fd, &ok, nullptr, deadline);
    return (image.fd >= 0 || close(fd) == 0) && ok;
}
// Test builds can slow down runtime image hashing to exercise the deadline.
void InjectRuntimeHashDelay([[maybe_unused]] Deadline deadline)
{
#if defined(IBMW_CAPTURE_TEST_HOOKS)
    if (const char* delay = getenv("IBMW_CAPTURE_INJECT_RUNTIME_HASH_DELAY_MS")) {
        constexpr uint64_t MAX_INJECTED_HASH_DELAY_MS = 10000;
        uint64_t delayMs = 0;
        if (!Expired(deadline) && ParseU64(delay, &delayMs) && delayMs <= MAX_INJECTED_HASH_DELAY_MS) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        }
    }
#endif
}
void WriteImageAttestation(std::ostringstream& json, const RuntimeImage& image, const std::string& observed,
                           bool visible, bool match)
{
    json << "{\"role\":" << J(image.role) << ",\"name\":" << J(image.name) << ",\"source\":" << J(image.source);
    json << ",\"expected_path\":" << J(image.path) << ",\"expected_sha256\":" << J(image.sha);
    json << ",\"observed_sha256\":" << J(observed) << ",\"observed_device_major\":" << major(image.identity.st_dev);
    json << ",\"observed_device_minor\":" << minor(image.identity.st_dev);
    json << ",\"observed_inode\":" << static_cast<uint64_t>(image.identity.st_ino);
    json << ",\"visible\":" << (visible ? "true" : "false") << ",\"matched\":" << (match ? "true" : "false") << '}';
}
bool ValidateRuntimeImages(pid_t pid, const Request& r, const std::string* prior, Deadline deadline,
                           std::string* attestation, std::vector<std::string>* reasons)
{
    std::ostringstream json;
    json << '[';
    bool all = true;
    for (size_t i = 0; i < r.images.size(); ++i) {
        const auto& image = r.images[i];
        std::string observed;
        InjectRuntimeHashDelay(deadline);
        const bool visible = image.source == "exe" ? ProcExeMatch(pid, image) : ProcMapsMatch(pid, image);
        struct stat retained {};
        const bool identityRetained =
            image.fd >= 0 && fstat(image.fd, &retained) == 0 && SameStat(retained, image.identity);
        const bool hashed = identityRetained && HashDeclaredImage(image, &observed, deadline) &&
                            fstat(image.fd, &retained) == 0 && SameStat(retained, image.identity);
        const bool match = visible && hashed && observed == image.sha;
        all = all && match;
        if (!match) {
            Reason(reasons, image.source == "exe" ? "runtime_executable_mismatch" : "runtime_maps_mismatch");
        }
        if (i) {
            json << ',';
        }
        WriteImageAttestation(json, image, observed, visible, match);
    }
    json << ']';
    *attestation = json.str();
    if (prior != nullptr && *prior != *attestation) {
        all = false;
        Reason(reasons, "runtime_images_changed_after_release");
    }
    return all;
}
short PeerShutdownEvents()
{
    short events = POLLHUP;
#if defined(POLLRDHUP)
    events = static_cast<short>(events | POLLRDHUP);
#endif
    return events;
}
bool ReceiveDrainedSeqpacketClosure(int fd, short revents)
{
    if ((revents & PeerShutdownEvents()) == 0) {
        return false;
    }
    auto receiveEof = [fd]() {
        char extra = 0;
        iovec vector{&extra, sizeof extra};
        std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
        msghdr message{};
        message.msg_iov = &vector;
        message.msg_iovlen = 1;
        message.msg_control = control.data();
        message.msg_controllen = control.size();
        ssize_t count = -1;
        do {
            count = recvmsg(fd, &message, MSG_DONTWAIT);
        } while (count < 0 && errno == EINTR);
        if (count != 0 || message.msg_flags != 0) {
            return false;
        }
        const cmsghdr* ancillary = CMSG_FIRSTHDR(&message);
        if (ancillary != nullptr && ancillary->cmsg_level == SOL_SOCKET && ancillary->cmsg_type == SCM_CREDENTIALS) {
            return false;
        }
        return ancillary == nullptr;
    };
    if (!receiveEof()) {
        return false;
    }

    pollfd drained{fd, static_cast<short>(POLLIN | PeerShutdownEvents()), 0};
    int polled = -1;
    do {
        polled = poll(&drained, 1, 0);
    } while (polled < 0 && errno == EINTR);
    if (polled != 1 || (drained.revents & PeerShutdownEvents()) == 0) {
        return false;
    }
    return receiveEof();
}
std::string Nonce()
{
    unsigned char b[NONCE_BYTES];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    size_t offset = 0;
    while (offset < sizeof(b)) {
        const ssize_t count = read(fd, b + offset, sizeof(b) - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            (void)close(fd);
            return {};
        }
        offset += static_cast<size_t>(count);
    }
    if (close(fd) != 0) {
        return {};
    }
    char x[NONCE_BYTES * HEX_CHARS_PER_BYTE + 1];
    for (int i = 0; i < NONCE_BYTES; ++i) {
        static_cast<void>(WriteDigits(x + i * HEX_CHARS_PER_BYTE, b[i], HEX_CHARS_PER_BYTE, HEX_BASE));
    }
    return std::string(x, NONCE_BYTES * HEX_CHARS_PER_BYTE);
}
// Opens component below the directory fd and closes fd; returns the new descriptor or -1 with errno set.
int OpenNextComponent(int fd, const std::string& component, bool final, int finalFlags)
{
    if (component.empty() || component == "." || component == ".." || component.size() > NAME_MAX) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    int next = openat(fd, component.c_str(), (final ? finalFlags : O_RDONLY | O_DIRECTORY | O_CLOEXEC) | O_NOFOLLOW);
    int saved = errno;
    if (close(fd) != 0 && next >= 0) {
        close(next);
        return -1;
    }
    if (next < 0) {
        errno = saved;
        return -1;
    }
    return next;
}
int OpenAbsolute(const std::string& p, int finalFlags, Deadline deadline)
{
    if (Expired(deadline)) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (p.size() < MIN_ABSOLUTE_PATH_CHARS || p[0] != '/' || p.back() == '/') {
        return -1;
    }
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t begin = 1;
    while (begin < p.size()) {
        if (Expired(deadline)) {
            close(fd);
            errno = ETIMEDOUT;
            return -1;
        }
        size_t end = p.find('/', begin);
        bool final = end == std::string::npos;
        fd = OpenNextComponent(fd, p.substr(begin, final ? end : end - begin), final, finalFlags);
        if (fd < 0 || final) {
            return fd;
        }
        begin = end + 1;
    }
    close(fd);
    return -1;
}

struct File {
    std::string name;
    std::string sha;
    off_t size = 0;
    dev_t dev = 0;
    ino_t ino = 0;
    timespec mt{};
};
bool Digits(std::string_view s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return isdigit(c); });
}
bool Token(std::string_view s)
{
    return !s.empty() && s.size() <= MAX_TOKEN_CHARS &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return isalnum(c) || c == '_' || c == '-'; });
}
// Accepts the file name suffix after "<prefix><sequence>.<token>.".
bool AllowedSuffix(std::string_view suffix, bool stage)
{
    if (stage && (suffix == "meta.json" || suffix == "seal.json")) {
        return true;
    }
    if (!stage) {
        return suffix == "exact.meta.json" || suffix == "exact.seal.json" || suffix == "ibce";
    }
    size_t dot = suffix.find('.');
    return dot == STAGE_SEQUENCE_DIGITS && Digits(suffix.substr(0, dot)) && suffix.substr(dot + 1) == "ibct";
}
bool AllowedName(const std::string& n)
{
    if (g_protocol_v2 && (n == "device_completion.json" || n == "device_runtime_attestation.json")) {
        return true;
    }
    constexpr std::string_view stagePrefix = "ibmw_dds_trace.";
    constexpr std::string_view exactPrefix = "ibmw_dds_exact.";
    const bool stage = n.rfind(stagePrefix, 0) == 0;
    const std::string_view prefix = stage ? stagePrefix : exactPrefix;
    if (n.size() > TAR_NAME_MAX_CHARS || (!stage && n.rfind(exactPrefix, 0) != 0)) {
        return false;
    }
    size_t a = n.find('.', prefix.size());
    size_t b = a == std::string::npos ? a : n.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos ||
        !Digits(std::string_view(n).substr(prefix.size(), a - prefix.size())) ||
        !Token(std::string_view(n).substr(a + 1, b - a - 1))) {
        return false;
    }
    return AllowedSuffix(std::string_view(n.data() + b + 1, n.size() - b - 1), stage);
}
bool WriteCaptureFile(int dirfd, const std::string& name, const std::string& data, Deadline deadline = Deadline::max())
{
    const int fd = openat(dirfd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    const bool ok = WriteAll(fd, data.data(), data.size(), deadline) && !Expired(deadline) && fdatasync(fd) == 0 &&
                    !Expired(deadline) && close(fd) == 0;
    if (!ok) {
        unlinkat(dirfd, name.c_str(), 0);
    }
    return ok;
}
bool SameStat(const struct stat& a, const struct stat& b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec;
}
// Opens a separate directory stream on dfd so that dfd itself stays usable.
DIR* OpenScanDirectory(int dfd)
{
    int scanfd = openat(dfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = scanfd < 0 ? nullptr : fdopendir(scanfd);
    if (!d && scanfd >= 0) {
        close(scanfd);
    }
    return d;
}
// Stats an entry and returns why it cannot be archived, or nullptr if it can.
const char* EntryRejection(int dfd, const std::string& n, uint64_t total, struct stat* entry)
{
    if (fstatat(dfd, n.c_str(), entry, AT_SYMLINK_NOFOLLOW)) {
        return "entry_stat_failed";
    }
    const struct stat& a = *entry;
    if (!AllowedName(n)) {
        return n.ends_with(".part") ? "part_file" : "invalid_filename";
    }
    if (!S_ISREG(a.st_mode)) {
        return S_ISLNK(a.st_mode) ? "symlink" : "special_file";
    }
    if (a.st_nlink != 1) {
        return "hardlink";
    }
    if (a.st_uid != getuid()) {
        return "wrong_owner";
    }
    if (a.st_mode & GROUP_WORLD_WRITE_BITS) {
        return "writable_by_group_or_world";
    }
    if (a.st_size < 0 || uint64_t(a.st_size) > kMaxMember || total > kMaxArchive - uint64_t(a.st_size)) {
        return "source_size_limit";
    }
    return nullptr;
}
// Hashes an entry and checks it did not change meanwhile; fills *file on success.
bool HashStableEntry(int dfd, const std::string& n, const struct stat& a, std::vector<std::string>* reasons,
                     Deadline deadline, File* file)
{
    struct stat b {
    }, c{};
    int fd = openat(dfd, n.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        Reason(reasons, "entry_open_failed");
        return false;
    }
    bool ok = false;
    std::string sha = HashFd(fd, &ok, nullptr, deadline);
    if (!ok && errno == ETIMEDOUT) {
        Reason(reasons, "timeout");
    }
    bool stable = fstat(fd, &b) == 0 && SameStat(a, b) && ok && fstat(fd, &c) == 0 && SameStat(b, c);
    if (close(fd) != 0) {
        stable = false;
    }
    if (!stable) {
        Reason(reasons, "entry_mutated");
        return false;
    }
    *file = {n, sha, b.st_size, b.st_dev, b.st_ino, b.st_mtim};
    return true;
}
std::vector<File> Scan(int dfd, std::vector<std::string>* reasons, Deadline deadline = Deadline::max())
{
    std::vector<File> out;
    uint64_t total = 0;
    size_t entries = 0;
    DIR* d = OpenScanDirectory(dfd);
    if (!d) {
        Reason(reasons, "scan_failed");
        return out;
    }
    while (auto* e = readdir(d)) {
        if (Expired(deadline)) {
            Reason(reasons, "timeout");
            break;
        }
        std::string n = e->d_name;
        if (n == "." || n == "..") {
            continue;
        }
        if (++entries > kMaxEntries) {
            Reason(reasons, "too_many_entries");
            break;
        }
        struct stat a {};
        if (const char* rejection = EntryRejection(dfd, n, total, &a)) {
            Reason(reasons, rejection);
            continue;
        }
        File file;
        if (HashStableEntry(dfd, n, a, reasons, deadline, &file)) {
            total += uint64_t(file.size);
            out.push_back(std::move(file));
        }
    }
    if (closedir(d) != 0) {
        Reason(reasons, "scan_close_failed");
    }
    std::sort(out.begin(), out.end(), [](const File& a, const File& b) { return a.name < b.name; });
    return out;
}
bool SameScans(const std::vector<File>& a, const std::vector<File>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].size != b[i].size || a[i].dev != b[i].dev || a[i].ino != b[i].ino ||
            a[i].mt.tv_sec != b[i].mt.tv_sec || a[i].mt.tv_nsec != b[i].mt.tv_nsec || a[i].sha != b[i].sha) {
            return false;
        }
    }
    return true;
}
std::string TreeHash(const std::vector<File>& fs)
{
    Sha256 h;
    for (const auto& f : fs) {
        h.Add(f.name.data(), f.name.size());
        char z = 0;
        h.Add(&z, 1);
        auto size = std::to_string(f.size);
        h.Add(size.data(), size.size());
        h.Add(&z, 1);
        h.Add(f.sha.data(), f.sha.size());
        char nl = '\n';
        h.Add(&nl, 1);
    }
    return h.Final();
}
// Writes v as a zero-padded octal field of n - 1 digits and a NUL; false if it does not fit.
bool Octal(char* p, size_t n, uint64_t v)
{
    const size_t digits = n - 1;
    uint64_t rest = v;
    for (size_t i = 0; i < digits; ++i) {
        rest /= OCTAL_BASE;
    }
    if (rest != 0) {
        return false;
    }
    *WriteDigits(p, v, digits, OCTAL_BASE) = '\0';
    return true;
}
bool TarHeader(int fd, const std::string& name, uint64_t size, Deadline deadline)
{
    std::array<char, TAR_BLOCK_SIZE> h{};
    // The ustar name field holds 100 bytes; keep a terminating NUL.
    if (name.empty() || name.size() > TAR_NAME_MAX_CHARS) {
        return false;
    }
    std::copy_n(name.data(), name.size(), h.data());
    const bool fieldsFit = Octal(h.data() + TAR_MODE_OFFSET, TAR_SHORT_FIELD_SIZE, TAR_MEMBER_MODE) &&
                           Octal(h.data() + TAR_UID_OFFSET, TAR_SHORT_FIELD_SIZE, 0) &&
                           Octal(h.data() + TAR_GID_OFFSET, TAR_SHORT_FIELD_SIZE, 0) &&
                           Octal(h.data() + TAR_SIZE_OFFSET, TAR_LONG_FIELD_SIZE, size) &&
                           Octal(h.data() + TAR_MTIME_OFFSET, TAR_LONG_FIELD_SIZE, 0);
    if (!fieldsFit) {
        return false;
    }
    std::fill_n(h.data() + TAR_CHECKSUM_OFFSET, TAR_SHORT_FIELD_SIZE, ' ');
    h[TAR_TYPEFLAG_OFFSET] = '0';
    std::copy_n("ustar", TAR_MAGIC_LENGTH, h.data() + TAR_MAGIC_OFFSET);
    h[TAR_MAGIC_OFFSET + TAR_MAGIC_LENGTH] = 0;
    std::copy_n("00", TAR_VERSION_LENGTH, h.data() + TAR_VERSION_OFFSET);
    unsigned sum = 0;
    for (unsigned char c : h) {
        sum += c;
    }
    // Fits: 512 bytes of at most 255 each stay below 8^6, so six octal digits suffice.
    static_cast<void>(
        WriteDigits(h.data() + TAR_CHECKSUM_OFFSET, sum, TAR_CHECKSUM_NUL_OFFSET - TAR_CHECKSUM_OFFSET, OCTAL_BASE));
    h[TAR_CHECKSUM_NUL_OFFSET] = 0;
    h[TAR_CHECKSUM_SPACE_OFFSET] = ' ';
    return WriteAll(fd, h.data(), h.size(), deadline);
}
bool TarEntry(int fd, const std::string& name, const std::string& data, Deadline deadline)
{
    if (!TarHeader(fd, name, data.size(), deadline) || !WriteAll(fd, data.data(), data.size(), deadline)) {
        return false;
    }
    std::array<char, TAR_BLOCK_SIZE> z{};
    size_t pad = (TAR_BLOCK_SIZE - data.size() % TAR_BLOCK_SIZE) % TAR_BLOCK_SIZE;
    return !pad || WriteAll(fd, z.data(), pad, deadline);
}
// Checks that the opened member is still the scanned private, single-link regular file.
bool OpenedAsScanned(int in, const File& file, struct stat* before)
{
    return fstat(in, before) == 0 && before->st_nlink == 1 && before->st_uid == getuid() &&
           !(before->st_mode & GROUP_WORLD_WRITE_BITS) && before->st_dev == file.dev && before->st_ino == file.ino &&
           before->st_size == file.size;
}
// Copies size bytes from in to out and hashes them.
bool CopyHashed(int in, int out, uint64_t size, Sha256* hash, Deadline deadline)
{
    std::array<char, COPY_BUFFER_BYTES> buffer{};
    uint64_t copied = 0;
    while (copied < size) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            return false;
        }
        size_t want = std::min<uint64_t>(buffer.size(), size - copied);
        ssize_t n = read(in, buffer.data(), want);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        hash->Add(buffer.data(), size_t(n));
        if (!WriteAll(out, buffer.data(), size_t(n), deadline)) {
            return false;
        }
        copied += size_t(n);
    }
    return true;
}
bool TarFile(int out, int dfd, const File& file, Deadline deadline)
{
    int in = openat(dfd, file.name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0) {
        return false;
    }
    struct stat before {
    }, after{};
    bool ok = OpenedAsScanned(in, file, &before) && TarHeader(out, file.name, file.size, deadline);
    Sha256 hash;
    ok = ok && CopyHashed(in, out, uint64_t(file.size), &hash, deadline);
    char extra;
    ssize_t extraCount = -1;
    do {
        extraCount = read(in, &extra, 1);
    } while (extraCount < 0 && errno == EINTR);
    ok = ok && extraCount == 0 && fstat(in, &after) == 0 && SameStat(before, after) && hash.Final() == file.sha;
    if (close(in) != 0) {
        ok = false;
    }
    std::array<char, TAR_BLOCK_SIZE> zero{};
    size_t pad = (TAR_BLOCK_SIZE - uint64_t(file.size) % TAR_BLOCK_SIZE) % TAR_BLOCK_SIZE;
    return ok && (!pad || WriteAll(out, zero.data(), pad, deadline));
}
bool RenameNoReplace(int rootfd, const std::string& tmp, const std::string& final)
{
#if defined(SYS_renameat2)
    return syscall(SYS_renameat2, rootfd, tmp.c_str(), rootfd, final.c_str(), 1U) == 0;
#else
    if (linkat(rootfd, tmp.c_str(), rootfd, final.c_str(), 0) != 0) {
        return false;
    }
    if (unlinkat(rootfd, tmp.c_str(), 0) == 0) {
        return true;
    }
    unlinkat(rootfd, final.c_str(), 0);
    return false;
#endif
}
// Removes a partly published archive and closes its descriptor; always returns false.
bool DiscardArchive(int rootfd, const std::string& name, int fd)
{
    unlinkat(rootfd, name.c_str(), 0);
    close(fd);
    return false;
}
bool PublishTar(int rootfd, int dirfd, const std::string& tmp, const std::string& final, const std::string& manifest,
                const std::vector<File>& files, std::string* sha, uint64_t* size, Deadline deadline)
{
    int fd = openat(rootfd, tmp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    bool ok =
        !Expired(deadline) && fchmod(fd, 0600) == 0 && TarEntry(fd, "device_capture_manifest.json", manifest, deadline);
    for (const auto& f : files) {
        ok = ok && TarFile(fd, dirfd, f, deadline);
    }
    std::array<char, TAR_END_OF_ARCHIVE_BYTES> z{};
    ok = ok && WriteAll(fd, z.data(), z.size(), deadline) && !Expired(deadline) && fdatasync(fd) == 0 &&
         !Expired(deadline);
    struct stat retained {
    }, published{};
    ok = ok && fstat(fd, &retained) == 0 && uint64_t(retained.st_size) <= kMaxArchive;
    if (!ok || !RenameNoReplace(rootfd, tmp, final)) {
        return DiscardArchive(rootfd, tmp, fd);
    }
    if (fsync(rootfd) != 0 || fstatat(rootfd, final.c_str(), &published, AT_SYMLINK_NOFOLLOW) != 0 ||
        retained.st_dev != published.st_dev || retained.st_ino != published.st_ino) {
        return DiscardArchive(rootfd, final, fd);
    }
    *sha = HashFd(fd, &ok, nullptr, deadline);
    *size = uint64_t(retained.st_size);
    if (close(fd) != 0) {
        ok = false;
    }
    if (!ok) {
        unlinkat(rootfd, final.c_str(), 0);
        sha->clear();
        *size = 0;
    }
    return ok;
}
std::string ReasonsJson(const std::vector<std::string>& r)
{
    std::string s = "[";
    for (size_t i = 0; i < r.size(); ++i) {
        if (i) {
            s += ',';
        }
        s += J(r[i]);
    }
    return s + "]";
}
void Result(bool valid, const std::string& challenge, const std::string& archive, const std::string& sha, uint64_t size,
            pid_t pid, uint64_t ticks, const std::vector<std::string>& reasons)
{
    std::ostringstream o;
    o << "{\"protocol\":\"";
    o << (g_protocol_v2 ? "mw_perf.ohos_remote_capture.result.v2" : "mw_perf.ohos_remote_capture.result.v1");
    o << "\",\"snapshot_valid\":" << (valid ? "true" : "false");
    o << ",\"semantic_validation\":false,\"archive_path\":" << J(archive) << ",\"archive_sha256\":" << J(sha);
    o << ",\"archive_size\":" << size << ",\"child_pid\":" << pid << ",\"child_start_time_ticks\":" << ticks;
    o << ",\"request_challenge\":" << J(challenge);
    o << ",\"reasons\":" << ReasonsJson(reasons);
    if (g_protocol_v2) {
        o << ",\"trust_registration\":{\"id\":" << J(g_trust_registration_id);
        o << ",\"sha256\":" << J(g_trust_registration_sha) << '}';
    }
    o << '}';
    std::string s = o.str();
    if (s.size() > kMaxResult) {
        s = std::string("{\"protocol\":\"") +
            (g_protocol_v2 ? "mw_perf.ohos_remote_capture.result.v2" : "mw_perf.ohos_remote_capture.result.v1") +
            "\",\"snapshot_valid\":false,\"semantic_validation\":false,\"reasons\":[\"result_too_large\"]}";
    }
    std::cout << s << '\n';
}
// Descriptors and identity of one capture run.
struct Capture {
    Request request;
    Deadline deadline;
    int rootfd = -1;
    int exefd = -1;
    int dirfd = -1;
    int nullfd = -1;
    int pipefd[2] = {-1, -1};
    int controlfd[2] = {-1, -1};
    struct stat exest {};
    std::string nonce;
    pid_t pid = -1;
    uint64_t ticks = 0;
    bool timedout = false;
    std::vector<std::string> reasons;
};
// Progress of the protocol v2 ready/release/completion handshake.
struct Handshake {
    std::string ready_attestation = "[]";
    std::string completion_attestation = "[]";
    bool ready_observed = false;
    bool completion_observed = false;
    bool completion_attested = false;
    bool evidence_released = false;
    bool completion_eof = false;
    bool gate_released = false;
};
// State of reaping the leader and its descendants.
struct Reaping {
    int status = 0;
    bool reaped = false;
    bool desc = false;
    bool adopted_reaped = false;
    std::map<pid_t, uint64_t> known;
};
// Snapshot evidence that goes into the manifest.
struct Evidence {
    std::string boot;
    bool completion_ok = false;
    std::string completion_document;
    std::string attestation_document;
    std::vector<File> files;
    std::string tree;
    std::string agent_sha;
    bool valid = false;
};

int SetupFailure(const Request& r, const std::string& reason)
{
    Result(false, r.challenge, "", "", 0, 0, 0, {reason});
    return EXIT_SETUP_FAILURE;
}
// Opens the run root and the SUT executable; returns the setup failure reason or nullptr.
const char* OpenRunRoot(Capture& c)
{
    c.rootfd = OpenAbsolute(c.request.root, O_RDONLY | O_DIRECTORY | O_CLOEXEC, c.deadline);
    c.exefd = OpenAbsolute(c.request.argv[0], O_RDONLY | O_CLOEXEC, c.deadline);
    struct stat rootst {};
    if (c.rootfd < 0 || fstat(c.rootfd, &rootst) != 0 || !S_ISDIR(rootst.st_mode) || rootst.st_uid != getuid() ||
        (rootst.st_mode & GROUP_WORLD_ACCESS_BITS)) {
        if (c.rootfd >= 0) {
            close(c.rootfd);
        }
        if (c.exefd >= 0) {
            close(c.exefd);
        }
        return "invalid_run_root";
    }
    if (c.exefd < 0 || fstat(c.exefd, &c.exest) != 0 || !S_ISREG(c.exest.st_mode) ||
        !(c.exest.st_mode & ANY_EXECUTE_BITS)) {
        if (c.exefd >= 0) {
            close(c.exefd);
        }
        close(c.rootfd);
        return "invalid_sut_executable";
    }
    return nullptr;
}
// Creates the private capture directory below the run root.
const char* CreateCaptureDirectory(Capture& c)
{
    c.nonce = Nonce();
    const std::string dirname = "capture-" + c.nonce;
    if (c.nonce.empty() || mkdirat(c.rootfd, dirname.c_str(), PRIVATE_DIRECTORY_MODE) != 0) {
        close(c.exefd);
        close(c.rootfd);
        return "capture_directory_create_failed";
    }
    c.dirfd = openat(c.rootfd, dirname.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat dirst {
    }, pathst{};
    if (c.dirfd < 0 || fstat(c.dirfd, &dirst) != 0 ||
        fstatat(c.rootfd, dirname.c_str(), &pathst, AT_SYMLINK_NOFOLLOW) != 0 || dirst.st_dev != pathst.st_dev ||
        dirst.st_ino != pathst.st_ino || dirst.st_uid != getuid() || fchmod(c.dirfd, PRIVATE_DIRECTORY_MODE) != 0) {
        if (c.dirfd >= 0) {
            close(c.dirfd);
        }
        close(c.exefd);
        close(c.rootfd);
        return "capture_directory_open_failed";
    }
    return nullptr;
}
// Opens, retains and hashes every declared runtime image before launch (protocol v2).
const char* VerifyPrelaunchImages(Capture& c)
{
    bool declarationsOk = true;
    bool executableDeclared = false;
    for (auto& image : c.request.images) {
        image.fd = OpenAbsolute(image.path, O_RDONLY | O_CLOEXEC, c.deadline);
        std::string actual;
        const bool retained = image.fd >= 0 && fstat(image.fd, &image.identity) == 0 && S_ISREG(image.identity.st_mode);
        const bool hashed = retained && HashDeclaredImage(image, &actual, c.deadline);
        declarationsOk = declarationsOk && hashed && actual == image.sha;
        executableDeclared = executableDeclared || (image.source == "exe" && image.path == c.request.argv[0] &&
                                                    SameStat(image.identity, c.exest));
    }
    if (Expired(c.deadline) || !declarationsOk || !executableDeclared) {
        close(c.dirfd);
        close(c.exefd);
        close(c.rootfd);
        return Expired(c.deadline)
                   ? "timeout"
                   : (declarationsOk ? "runtime_executable_declaration_missing" : "prelaunch_image_hash_mismatch");
    }
    return nullptr;
}
// Passes the capture directory to the child, becomes subreaper and forwards termination signals.
const char* InstallContainment(Capture& c)
{
    int flags = fcntl(c.dirfd, F_GETFD);
    struct sigaction action {};
    action.sa_handler = ForwardSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (flags < 0 || fcntl(c.dirfd, F_SETFD, flags & ~FD_CLOEXEC) != 0 ||
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0 || sigaction(SIGTERM, &action, nullptr) != 0 ||
        sigaction(SIGINT, &action, nullptr) != 0 || sigaction(SIGHUP, &action, nullptr) != 0) {
        close(c.dirfd);
        close(c.exefd);
        close(c.rootfd);
        return "containment_setup_failed";
    }
    return nullptr;
}
std::vector<std::string> ChildEnvironment(const Capture& c)
{
    const Request& r = c.request;
    std::vector<std::string> envs = r.env;
    auto add = [&envs](const std::string& n, const std::string& v) { envs.push_back(n + "=" + v); };
    add("MW_PERF_RUN_ID", r.run);
    add("MW_PERF_CAPABILITY_ID", r.cap);
    add("MW_PERF_PATH_ID", r.path);
    add("MW_PERF_DEPLOYMENT_MODE", "managed");
    add("MW_PERF_COMM_TRACE_DIR_FD", std::to_string(c.dirfd));
    add("MW_PERF_TOPOLOGY_GENERATION", r.gen);
    add("MW_PERF_TOPOLOGY_SHA256", r.topo);
    add("IBMW_COMM_TRACE", r.mode);
    add("IBMW_COMM_TRACE_SINK", "managed");
    if (g_protocol_v2) {
        add("MW_PERF_CAPTURE_PROTOCOL", "v2");
        add("MW_PERF_CAPTURE_ROLE", r.role);
        add("MW_PERF_CAPTURE_CAMPAIGN_ID", r.campaign);
        add("MW_PERF_CAPTURE_FAULT", r.fault);
        add("MW_PERF_CAPTURE_CONTRACT_ID", r.contract);
        add("MW_PERF_CAPTURE_CONTRACT_SHA256", r.contract_sha);
        add("MW_PERF_CAPTURE_WORKLOAD_ID", r.workload);
    }
    if (r.exact) {
        add("MW_PERF_EXACT_REQUIRED", "1");
    }
    return envs;
}
// Closes every descriptor opened for the launch after a failure before or at fork.
void CloseLaunchFds(Capture& c)
{
    if (g_protocol_v2) {
        close(c.controlfd[0]);
        close(c.controlfd[1]);
    }
    close(c.pipefd[0]);
    close(c.pipefd[1]);
    close(c.nullfd);
    close(c.dirfd);
    close(c.exefd);
    close(c.rootfd);
}
// Opens /dev/null, the exec status pipe and (protocol v2) the credential-passing control socket.
const char* OpenChannels(Capture& c, std::vector<std::string>* envs)
{
    c.nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (c.nullfd < 0 || pipe2(c.pipefd, O_CLOEXEC) != 0 ||
        (g_protocol_v2 && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, c.controlfd) != 0)) {
        if (c.nullfd >= 0) {
            close(c.nullfd);
        }
        close(c.dirfd);
        close(c.exefd);
        close(c.rootfd);
        return "status_pipe_failed";
    }
    if (g_protocol_v2) {
        const int enabled = 1;
        if (setsockopt(c.controlfd[0], SOL_SOCKET, SO_PASSCRED, &enabled, sizeof enabled) != 0) {
            CloseLaunchFds(c);
            return "control_socket_credentials_failed";
        }
        envs->push_back(std::string("MW_PERF_CAPTURE_CONTROL_FD") + "=" + std::to_string(c.controlfd[1]));
    }
    return nullptr;
}
// Runs in the forked child: isolates it and executes the validated SUT descriptor.
[[noreturn]] void ExecChild(const Capture& c, char* const * av, char* const * ev, pid_t expectedParent)
{
    int e = 0;
    if (g_protocol_v2) {
        for (int fd : {c.controlfd[1]}) {
            const int inheritedFlags = fcntl(fd, F_GETFD);
            if (inheritedFlags < 0 || fcntl(fd, F_SETFD, inheritedFlags & ~FD_CLOEXEC) != 0) {
                e = errno ? errno : EIO;
                WriteAll(c.pipefd[1], &e, sizeof e);
                _exit(CHILD_EXIT_SETUP_FAILED);
            }
        }
    }
    if (close(c.pipefd[0]) != 0 || setpgid(0, 0) != 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 ||
        getppid() != expectedParent || dup2(c.nullfd, STDIN_FILENO) < 0 || dup2(c.nullfd, STDOUT_FILENO) < 0 ||
        dup2(c.nullfd, STDERR_FILENO) < 0 || !CloseOtherFds(c.dirfd, c.pipefd[1], c.exefd, {c.controlfd[1]})) {
        e = errno ? errno : EIO;
        WriteAll(c.pipefd[1], &e, sizeof e);
        _exit(CHILD_EXIT_SETUP_FAILED);
    }
    fexecve(c.exefd, av, ev);
    e = errno;
    WriteAll(c.pipefd[1], &e, sizeof e);
    _exit(CHILD_EXIT_EXEC_FAILED);
}
// Forks the SUT; in the parent returns the setup failure reason or nullptr.
const char* LaunchChild(Capture& c, std::vector<std::string>& envs)
{
    std::vector<char*> av;
    std::vector<char*> ev;
    for (auto& s : c.request.argv) {
        av.push_back(s.data());
    }
    av.push_back(nullptr);
    for (auto& s : envs) {
        ev.push_back(s.data());
    }
    ev.push_back(nullptr);
    const pid_t expectedParent = getpid();
    if (Expired(c.deadline)) {
        CloseLaunchFds(c);
        return "timeout";
    }
#if defined(IBMW_CAPTURE_TEST_HOOKS)
    if (getenv("IBMW_CAPTURE_INJECT_FORK_FAILURE") == nullptr) {
        c.pid = fork();
    } else {
        errno = EAGAIN;
    }
#else
    c.pid = fork();
#endif
    if (c.pid < 0) {
        CloseLaunchFds(c);
        return "fork_failed";
    }
    if (c.pid == 0) {
        ExecChild(c, av.data(), ev.data(), expectedParent);
    }
    return nullptr;
}
// Prepares the capture and launches the child; returns the setup failure reason or nullptr.
const char* Prepare(Capture& c)
{
    if (const char* failure = OpenRunRoot(c)) {
        return failure;
    }
    if (const char* failure = CreateCaptureDirectory(c)) {
        return failure;
    }
    if (g_protocol_v2) {
        if (const char* failure = VerifyPrelaunchImages(c)) {
            return failure;
        }
    }
    if (const char* failure = InstallContainment(c)) {
        return failure;
    }
    std::vector<std::string> envs = ChildEnvironment(c);
    if (const char* failure = OpenChannels(c, &envs)) {
        return failure;
    }
    return LaunchChild(c, envs);
}
// Parent side after fork: closes the child's ends and records the child's start time.
void AwaitStart(Capture& c)
{
    if (close(c.nullfd) != 0) {
        Reason(&c.reasons, "close_failed");
    }
    if (close(c.pipefd[1]) != 0) {
        Reason(&c.reasons, "close_failed");
    }
    if (g_protocol_v2) {
        close(c.controlfd[1]);
    }
    if (setpgid(c.pid, c.pid) != 0 && errno != EACCES) {
        Reason(&c.reasons, "setpgid_failed");
    }
    if (close(c.exefd) != 0) {
        Reason(&c.reasons, "close_failed");
    }
    for (int i = 0; i < START_TICKS_ATTEMPTS && c.ticks == 0 && !Expired(c.deadline); ++i) {
        ProcStart(c.pid, &c.ticks);
        if (!c.ticks) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    if (!c.ticks) {
        Reason(&c.reasons, "child_start_ticks_unavailable");
    }
}
// Waits for the exec status pipe to close (exec succeeded) or to carry an errno.
void AwaitExec(Capture& c)
{
    int execerr = 0;
    ssize_t en = -1;
    pollfd execDescriptor{c.pipefd[0], POLLIN | POLLHUP, 0};
    const int execPolled = PollUntil(&execDescriptor, c.deadline);
    c.timedout = execPolled == 0;
    if (execPolled > 0) {
        do {
            en = read(c.pipefd[0], &execerr, sizeof execerr);
        } while (en < 0 && errno == EINTR);
    } else if (execPolled < 0) {
        Reason(&c.reasons, "exec_status_failed");
    }
    if (close(c.pipefd[0]) != 0) {
        Reason(&c.reasons, "close_failed");
    }
    if (c.timedout) {
        Reason(&c.reasons, "timeout");
    } else if (en != 0) {
        Reason(&c.reasons, en == sizeof execerr ? "exec_failed" : "exec_status_failed");
    }
}
// Waits for the ready marker, attests the runtime images and releases the gate.
void AwaitReady(Capture& c, Handshake& h)
{
    pollfd descriptor{c.controlfd[0], POLLIN | POLLHUP, 0};
    const auto readyDeadline =
        std::min(c.deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(c.request.ready_timeout));
    const int polled = PollUntil(&descriptor, readyDeadline);
    std::string markerFailure;
    if (polled != 1 || !ReceiveAuthenticatedMarker(c.controlfd[0], 'R', c.pid, c.ticks, &markerFailure)) {
        Reason(&c.reasons, "handshake_missing");
        if (polled == 0) {
            c.timedout = true;
            Reason(&c.reasons, "timeout");
        }
        if (!markerFailure.empty()) {
            Reason(&c.reasons, "handshake_" + markerFailure);
        }
    } else {
        h.ready_observed = true;
    }
    if (h.ready_observed &&
        ValidateRuntimeImages(c.pid, c.request, nullptr, c.deadline, &h.ready_attestation, &c.reasons)) {
        const char grant = 'G';
        h.gate_released = send(c.controlfd[0], &grant, 1, MSG_NOSIGNAL) == 1;
        if (!h.gate_released) {
            Reason(&c.reasons, "release_write_failed");
        }
    }
}
void AwaitCompletionMarker(Capture& c, Handshake& h)
{
    pollfd completionDescriptor{c.controlfd[0], POLLIN | POLLHUP, 0};
    const auto completionDeadline = std::min(
        c.deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(c.request.completion_timeout));
    std::string markerFailure;
    while (std::chrono::steady_clock::now() < completionDeadline && !h.completion_observed) {
        int completionPolled = PollUntil(&completionDescriptor, completionDeadline);
        if (completionPolled < 0) {
            Reason(&c.reasons, "completion_poll_failed");
            break;
        }
        if (completionPolled != 1) {
            continue;
        }
        markerFailure.clear();
        if (ReceiveAuthenticatedMarker(c.controlfd[0], 'C', c.pid, c.ticks, &markerFailure)) {
            h.completion_observed = true;
            continue;
        }
        Reason(&c.reasons, "completion_missing_or_malformed");
        if (!markerFailure.empty()) {
            Reason(&c.reasons, "completion_" + markerFailure);
        }
        break;
    }
    if (!h.completion_observed) {
        Reason(&c.reasons, "completion_missing_or_malformed");
        if (Expired(completionDeadline)) {
            c.timedout = true;
            Reason(&c.reasons, "timeout");
        }
    }
}
// Waits for completion, re-attests the live runtime images and releases the evidence.
void AttestCompletion(Capture& c, Handshake& h)
{
    AwaitCompletionMarker(c, h);
    if (h.completion_observed && IdentityAlive(c.pid, c.ticks)) {
        h.completion_attested = ValidateRuntimeImages(c.pid, c.request, &h.ready_attestation, c.deadline,
                                                      &h.completion_attestation, &c.reasons);
    } else if (h.completion_observed) {
        Reason(&c.reasons, "completion_not_live");
    }
    if (h.completion_attested) {
        const char evidence = 'E';
        h.evidence_released = send(c.controlfd[0], &evidence, 1, MSG_NOSIGNAL) == 1;
        if (!h.evidence_released) {
            Reason(&c.reasons, "evidence_release_write_failed");
        }
    }
}
// Waits for the child to close its end of the control socket after the evidence release.
void AwaitCompletionEof(Capture& c, Handshake& h)
{
    pollfd eofDescriptor{c.controlfd[0], static_cast<short>(POLLIN | PeerShutdownEvents()), 0};
    const auto eofDeadline = std::min(
        c.deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(c.request.completion_timeout));
    while (std::chrono::steady_clock::now() < eofDeadline && !h.completion_eof) {
        int eofPolled = PollUntil(&eofDescriptor, eofDeadline);
        if (eofPolled < 0) {
            Reason(&c.reasons, "completion_poll_failed");
            break;
        }
        if (eofPolled != 1) {
            continue;
        }
        if (!ReceiveDrainedSeqpacketClosure(c.controlfd[0], eofDescriptor.revents)) {
            Reason(&c.reasons, "completion_missing_or_malformed");
            break;
        }
        h.completion_eof = true;
    }
    if (!h.completion_eof) {
        Reason(&c.reasons, "completion_missing_or_malformed");
        if (Expired(eofDeadline)) {
            c.timedout = true;
            Reason(&c.reasons, "timeout");
        }
    }
}
void RunHandshake(Capture& c, Handshake& h)
{
    AwaitReady(c, h);
    if (h.gate_released) {
        AttestCompletion(c, h);
    }
    if (h.evidence_released) {
        AwaitCompletionEof(c, h);
    }
    if (close(c.controlfd[0]) != 0) {
        Reason(&c.reasons, "close_failed");
    }
}
void ReapOnce(Capture& c, Reaping& p)
{
    ReapNonblocking(c.pid, &p.status, &p.reaped, &p.adopted_reaped, &c.reasons);
    p.desc = p.desc || p.adopted_reaped || p.known.size() > 1;
}
// After the SIGTERM grace period: SIGKILL the leader group and every known identity.
void KillAfterGrace(Capture& c, Reaping& p)
{
    Reason(&c.reasons, "sigkill_escalation");
    SignalLeaderGroup(c.pid, c.ticks, SIGKILL, &c.reasons);
    SignalIdentities(p.known, SIGKILL, c.pid, &c.reasons);
    auto killDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < killDeadline && !p.reaped) {
        DiscoverDescendants(c.pid, &p.known);
        SignalIdentities(p.known, SIGKILL, c.pid, &c.reasons);
        ReapNonblocking(c.pid, &p.status, &p.reaped, &p.adopted_reaped, &c.reasons);
        if (!p.reaped) {
            std::this_thread::sleep_for(REAP_POLL_INTERVAL);
        }
    }
    if (!p.reaped) {
        Reason(&c.reasons, "reap_deadline_exceeded");
    }
}
// Terminates the leader group after the deadline, escalating to SIGKILL after a grace period.
void TerminateAfterTimeout(Capture& c, Reaping& p)
{
    c.timedout = true;
    Reason(&c.reasons, "timeout");
    SignalLeaderGroup(c.pid, c.ticks, SIGTERM, &c.reasons);
    SignalIdentities(p.known, SIGTERM, c.pid, &c.reasons);
    auto grace = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < grace) {
        if (DiscoverDescendants(c.pid, &p.known)) {
            p.desc = true;
        }
        SignalIdentities(p.known, SIGTERM, c.pid, &c.reasons);
        ReapOnce(c, p);
        if (p.reaped) {
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    if (!p.reaped) {
        KillAfterGrace(c, p);
    }
}
// Waits for the leader, terminating descendants as soon as they appear.
void ReapLeader(Capture& c, Reaping& p)
{
    if (c.ticks) {
        p.known[c.pid] = c.ticks;
    }
    while (!p.reaped) {
        if (DiscoverDescendants(c.pid, &p.known)) {
            p.desc = true;
            SignalLeaderGroup(c.pid, c.ticks, SIGTERM, &c.reasons);
            SignalIdentities(p.known, SIGTERM, c.pid, &c.reasons);
        }
        ReapOnce(c, p);
        if (p.reaped) {
            break;
        }
        if (g_forwarded_signal != 0) {
            const int forwarded = static_cast<int>(g_forwarded_signal);
            g_forwarded_signal = 0;
            SignalLeaderGroup(c.pid, c.ticks, forwarded, &c.reasons);
            SignalIdentities(p.known, forwarded, c.pid, &c.reasons);
        }
        if (c.timedout || Expired(c.deadline)) {
            TerminateAfterTimeout(c, p);
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
}
bool NoneAlive(const std::map<pid_t, uint64_t>& known)
{
    return std::none_of(known.begin(), known.end(),
                        [](const auto& item) { return IdentityAlive(item.first, item.second); });
}
// Terminates and reaps descendants adopted after the leader exited.
void ReapAdopted(Capture& c, Reaping& p)
{
    DiscoverDescendants(c.pid, &p.known);
    SignalIdentities(p.known, SIGTERM, c.pid, &c.reasons);
    auto adoptedGrace = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < adoptedGrace) {
        if (DiscoverDescendants(c.pid, &p.known)) {
            p.desc = true;
        }
        SignalIdentities(p.known, SIGTERM, c.pid, &c.reasons);
        ReapOnce(c, p);
        if (NoneAlive(p.known)) {
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    SignalIdentities(p.known, SIGKILL, c.pid, &c.reasons);
    auto adoptedKill = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < adoptedKill) {
        DiscoverDescendants(c.pid, &p.known);
        SignalIdentities(p.known, SIGKILL, c.pid, &c.reasons);
        ReapNonblocking(c.pid, &p.status, &p.reaped, &p.adopted_reaped, &c.reasons);
        if (NoneAlive(p.known)) {
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    DiscoverDescendants(c.pid, &p.known);
    ReapNonblocking(c.pid, &p.status, &p.reaped, &p.adopted_reaped, &c.reasons);
}
bool IdentitySurvived(Capture& c, const Reaping& p)
{
    bool identitySurvived = false;
    for (const auto& [recordedPid, recordedStart] : p.known) {
        if (IdentityAlive(recordedPid, recordedStart)) {
            identitySurvived = true;
            Reason(&c.reasons, recordedPid == c.pid ? "leader_identity_survived" : "descendant_identity_survived");
        }
    }
    return identitySurvived;
}
std::string CompletionDocument(const Capture& c, const Handshake& h, const std::string& boot)
{
    const Request& r = c.request;
    std::ostringstream completionJson;
    completionJson << "{\"boot_id\":" << J(boot) << ",\"campaign_id\":" << J(r.campaign);
    completionJson << ",\"capture_role\":" << J(r.role) << ",\"child_pid\":" << c.pid;
    completionJson << ",\"child_start_time_ticks\":" << c.ticks << ",\"complete\":true,\"completion_attested\":true";
    completionJson << ",\"completion_images_sha256\":" << J(Hash(h.completion_attestation));
    completionJson << ",\"completion_images\":" << h.completion_attestation;
    completionJson << ",\"completion_eof_observed\":true,\"evidence_released\":true"
                      ",\"protocol\":\"mw_perf.ohos_device_completion.v2\"";
    completionJson << ",\"ready\":true,\"ready_attested\":true,\"ready_images_sha256\":";
    completionJson << J(Hash(h.ready_attestation));
    completionJson << ",\"released\":true,\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run);
    completionJson << '}';
    return completionJson.str();
}
std::string AttestationDocument(const Capture& c, const Handshake& h, const std::string& boot)
{
    const Request& r = c.request;
    std::ostringstream attestationJson;
    attestationJson << "{\"boot_id\":" << J(boot) << ",\"campaign_id\":" << J(r.campaign);
    attestationJson << ",\"capture_role\":" << J(r.role) << ",\"child_pid\":" << c.pid;
    attestationJson << ",\"child_start_time_ticks\":" << c.ticks << ",\"completion_attested\":true";
    attestationJson << ",\"completion_images\":" << h.completion_attestation;
    attestationJson << ",\"completion_images_sha256\":" << J(Hash(h.completion_attestation));
    attestationJson << ",\"completion_eof_observed\":true,\"evidence_released\":true,\"live_images\":";
    attestationJson << h.ready_attestation << ",\"prelaunch_images\":" << RuntimeImagesJson(r.images);
    attestationJson << ",\"protocol\":\"mw_perf.ohos_runtime_attestation.v2\",\"ready_attested\":true";
    attestationJson << ",\"ready_images_sha256\":" << J(Hash(h.ready_attestation));
    attestationJson << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run) << '}';
    return attestationJson.str();
}
// Writes the device completion and runtime attestation files and releases the image descriptors.
void WriteDeviceDocuments(Capture& c, const Handshake& h, Evidence& e)
{
    e.completion_document = CompletionDocument(c, h, e.boot);
    e.attestation_document = AttestationDocument(c, h, e.boot);
    if (!e.completion_ok || !h.gate_released ||
        !WriteCaptureFile(c.dirfd, "device_completion.json", e.completion_document, c.deadline) ||
        !WriteCaptureFile(c.dirfd, "device_runtime_attestation.json", e.attestation_document, c.deadline)) {
        if (Expired(c.deadline)) {
            Reason(&c.reasons, "timeout");
        }
        Reason(&c.reasons, "device_attestation_write_failed");
    }
    for (auto& image : c.request.images) {
        if (image.fd >= 0 && close(image.fd) != 0) {
            Reason(&c.reasons, "close_failed");
        }
        image.fd = -1;
    }
}
// Scans the capture directory twice, records the tree hash and hashes the agent itself.
void CollectFiles(Capture& c, Evidence& e)
{
    auto first = Scan(c.dirfd, &c.reasons, c.deadline);
    if (!Expired(c.deadline)) {
        std::this_thread::sleep_for(std::min(SCAN_SETTLE_DELAY, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                    c.deadline - std::chrono::steady_clock::now())));
    }
    e.files = Scan(c.dirfd, &c.reasons, c.deadline);
    if (!SameScans(first, e.files)) {
        Reason(&c.reasons, "entries_changed_between_scans");
    }
    e.tree = TreeHash(e.files);
    int self = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    bool hashok = false;
    if (self >= 0) {
        e.agent_sha = HashFd(self, &hashok, nullptr, c.deadline);
    }
    if (self < 0 || !hashok || close(self) != 0) {
        Reason(&c.reasons, "agent_hash_failed");
    }
}
void WriteManifestHead(std::ostringstream& m, const Capture& c, const Reaping& p, const Evidence& e)
{
    const Request& r = c.request;
    const std::string requestSha = Hash(CanonicalRequest(r));
    m << "{\"protocol\":\"" << (g_protocol_v2 ? "mw_perf.ohos_remote_capture.v2" : "mw_perf.ohos_remote_capture.v1");
    m << "\",\"nonce\":" << J(c.nonce) << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run);
    m << ",\"capability_id\":" << J(r.cap) << ",\"path_id\":" << J(r.path) << ",\"topology_generation\":" << J(r.gen);
    m << ",\"topology_sha256\":" << J(r.topo) << ",\"trace_mode\":" << J(r.mode);
    m << ",\"exact_required\":" << (r.exact ? "true" : "false") << ",\"boot_id\":" << J(e.boot);
    m << ",\"agent_executable_sha256\":" << J(e.agent_sha) << ",\"request_sha256\":" << J(requestSha);
    m << ",\"child_pid\":" << c.pid << ",\"child_start_time_ticks\":" << c.ticks << ",\"wait_status\":" << p.status;
    m << ",\"graceful\":" << ((p.reaped && WIFEXITED(p.status) && !c.timedout) ? "true" : "false");
    m << ",\"no_escalation\":";
    m << (std::find(c.reasons.begin(), c.reasons.end(), "sigkill_escalation") == c.reasons.end() ? "true" : "false");
    m << ",\"descendant_policy\":\"forbid\",\"descendant_detected\":" << (p.desc ? "true" : "false");
    m << ",\"semantic_validation\":false";
}
void WriteManifestV2(std::ostringstream& m, const Capture& c, const Handshake& h, const Evidence& e)
{
    const Request& r = c.request;
    m << ",\"campaign_id\":" << J(r.campaign) << ",\"capture_role\":" << J(r.role) << ",\"fault\":" << J(r.fault);
    m << ",\"workload_id\":" << J(r.workload) << ",\"registration_contract\":{\"id\":" << J(r.contract);
    m << ",\"sha256\":" << J(r.contract_sha) << "},\"trust_registration\":{\"id\":" << J(r.trust_registration);
    m << ",\"sha256\":" << J(r.trust_registration_sha) << "},\"runtime_images\":" << RuntimeImagesJson(r.images);
    m << ",\"completion_attested\":" << (h.completion_attested ? "true" : "false");
    m << ",\"completion_eof_observed\":" << (h.completion_eof ? "true" : "false");
    m << ",\"completion_images\":" << h.completion_attestation;
    m << ",\"completion_images_sha256\":" << J(Hash(h.completion_attestation));
    m << ",\"evidence_released\":" << (h.evidence_released ? "true" : "false");
    m << ",\"ready_images_sha256\":" << J(Hash(h.ready_attestation));
    m << ",\"ready_attested\":" << (h.ready_observed && h.gate_released ? "true" : "false");
    m << ",\"ready_observed\":" << (h.ready_observed ? "true" : "false");
    m << ",\"release_granted\":" << (h.gate_released ? "true" : "false");
    m << ",\"completion_observed\":" << (e.completion_ok ? "true" : "false");
    m << ",\"device_completion_sha256\":" << J(Hash(e.completion_document));
    m << ",\"device_runtime_attestation_sha256\":" << J(Hash(e.attestation_document));
}
std::string Manifest(const Capture& c, const Handshake& h, const Reaping& p, const Evidence& e)
{
    std::ostringstream m;
    WriteManifestHead(m, c, p, e);
    if (g_protocol_v2) {
        WriteManifestV2(m, c, h, e);
    }
    m << ",\"source_files\":[";
    for (size_t i = 0; i < e.files.size(); ++i) {
        if (i) {
            m << ',';
        }
        m << "{\"name\":" << J(e.files[i].name) << ",\"size\":" << e.files[i].size;
        m << ",\"sha256\":" << J(e.files[i].sha) << '}';
    }
    m << "],\"archive_tree_sha256\":" << J(e.tree) << ",\"snapshot_valid\":" << (e.valid ? "true" : "false");
    m << ",\"reasons\":" << ReasonsJson(c.reasons) << '}';
    return m.str();
}
// Collects the evidence, publishes the archive and prints the result.
int Publish(Capture& c, const Handshake& h, const Reaping& p)
{
    const Request& r = c.request;
    if (p.desc) {
        Reason(&c.reasons, "descendant_detected");
    }
    if (!p.reaped || !WIFEXITED(p.status) || WEXITSTATUS(p.status) != 0) {
        Reason(&c.reasons, "child_not_zero_exit");
    }
    Evidence e;
    e.completion_ok =
        !g_protocol_v2 || (h.completion_observed && h.completion_attested && h.evidence_released && h.completion_eof);
    e.boot = BootId();
    if (e.boot.empty()) {
        Reason(&c.reasons, "boot_id_unavailable");
    }
    if (g_protocol_v2) {
        WriteDeviceDocuments(c, h, e);
    }
    CollectFiles(c, e);
    e.valid = c.reasons.empty();
    const std::string manifest = Manifest(c, h, p, e);
    std::string final = "capture-" + r.challenge + ".tar";
    std::string tmp = "." + final + ".tmp-" + c.nonce;
    std::string archiveSha;
    uint64_t archiveSize = 0;
    bool valid = e.valid;
    if (valid && !PublishTar(c.rootfd, c.dirfd, tmp, final, manifest, e.files, &archiveSha, &archiveSize, c.deadline)) {
        if (Expired(c.deadline)) {
            Reason(&c.reasons, "timeout");
        }
        Reason(&c.reasons, "archive_publish_failed");
        valid = false;
    }
    if (close(c.dirfd) != 0 || close(c.rootfd) != 0) {
        Reason(&c.reasons, "close_failed");
        valid = false;
    }
    Result(valid, r.challenge, valid ? r.root + "/" + final : "", valid ? archiveSha : "", valid ? archiveSize : 0,
           c.pid, c.ticks, c.reasons);
    return valid ? 0 : 1;
}
int RunAgent(int argc, char** argv)
{
    Capture c;
    std::string why;
    if (!Parse(argc, argv, &c.request, &why)) {
        return SetupFailure(c.request, why);
    }
    c.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(c.request.timeout);
    if (const char* failure = Prepare(c)) {
        return SetupFailure(c.request, failure);
    }
    AwaitStart(c);
    AwaitExec(c);
    Handshake h;
    h.gate_released = !g_protocol_v2;
    if (g_protocol_v2 && !c.timedout) {
        RunHandshake(c, h);
    }
    Reaping p;
    ReapLeader(c, p);
    ReapAdopted(c, p);
    if (IdentitySurvived(c, p)) {
        if (close(c.dirfd) != 0 || close(c.rootfd) != 0) {
            Reason(&c.reasons, "close_failed");
        }
        Result(false, c.request.challenge, "", "", 0, c.pid, c.ticks, c.reasons);
        return 1;
    }
    return Publish(c, h, p);
}
} // namespace
} // namespace mw_perf_capture

int main(int argc, char** argv)
{
    return mw_perf_capture::RunAgent(argc, argv);
}
