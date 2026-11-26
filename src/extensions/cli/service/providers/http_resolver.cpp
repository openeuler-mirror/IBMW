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

#include "http_resolver.h"

#include <algorithm>
#include <cstdint>
#include <cerrno>
#include <climits>
#include <csignal>
#include <filesystem>
#include <stdexcept>
#include <system_error>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace ibmw::discovery {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kMaxReply = 16384;

class Fd {
public:
    explicit Fd(int value) : value_(value)
    {
        if (value < 0) {
            throw std::system_error(errno, std::generic_category(), "DNS pipe");
        }
    }
    ~Fd() { Close(); }
    void Close()
    {
        if (value_ >= 0) {
            close(value_);
        }
        value_ = -1;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int Get() const { return value_; }

private:
    int value_;
};

class Child {
public:
    explicit Child(pid_t pid) : pid_(pid) {}
    ~Child()
    {
        if (pid_ <= 0) {
            return;
        }
        // Never wait for getaddrinfo to return. Kill first, then reap our own child
        // before unloading this DSO. As with socket cancellation, OS scheduling is
        // outside the deadline guarantee; no DNS worker survives the query.
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
        }
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    bool Finished()
    {
        int status = 0;
        const auto result = waitpid(pid_, &status, WNOHANG);
        if (result == 0 || (result < 0 && errno == EINTR)) {
            return false;
        }
        pid_ = -1;
        if (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("HTTP service discovery name resolution failed.");
        }
        return true;
    }

private:
    pid_t pid_;
};

class SpawnActions {
public:
    SpawnActions() { Check(posix_spawn_file_actions_init(&actions_)); }
    ~SpawnActions() { posix_spawn_file_actions_destroy(&actions_); }
    posix_spawn_file_actions_t* Get() { return &actions_; }
    static void Check(int error)
    {
        if (error) {
            throw std::system_error(error, std::generic_category(), "DNS helper spawn");
        }
    }

private:
    posix_spawn_file_actions_t actions_;
};

int RemainingMs(Clock::time_point deadline)
{
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (left <= 0) {
        throw std::runtime_error("HTTP service discovery timed out.");
    }
    return static_cast<int>(std::min<int64_t>(left, INT_MAX));
}
constexpr int MIN_HELPER_FD = STDERR_FILENO + 1;
constexpr size_t READ_CHUNK_BYTES = 1024;
constexpr size_t MAX_RESOLVED_ADDRESSES = 128;

// Reads the helper output; both output and process exit must complete within the same deadline.
std::string ReadHelperReply(const Fd& input, Child& child, Clock::time_point deadline)
{
    if (fcntl(input.Get(), F_SETFL, O_NONBLOCK) < 0) {
        throw std::system_error(errno, std::generic_category(), "DNS pipe flags");
    }
    std::string reply;
    bool finished = false;
    while (true) {
        const auto remaining = RemainingMs(deadline);
        if (!finished) {
            finished = child.Finished();
        }
        char buffer[READ_CHUNK_BYTES];
        const auto count = read(input.Get(), buffer, sizeof(buffer));
        if (count > 0) {
            reply.append(buffer, static_cast<size_t>(count));
            if (reply.size() > kMaxReply) {
                throw std::runtime_error("DNS reply exceeds size limit.");
            }
            continue;
        }
        if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            throw std::system_error(errno, std::generic_category(), "DNS pipe read");
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (finished) {
            break;
        }
        pollfd descriptor{input.Get(), POLLIN, 0};
        // EOF can precede waitable exit by a scheduling tick.
        if (poll(count == 0 ? nullptr : &descriptor, count == 0 ? 0 : 1,
                 count == 0 ? std::min(remaining, 1) : remaining) < 0 &&
            errno != EINTR) {
            throw std::system_error(errno, std::generic_category(), "DNS pipe poll");
        }
    }
    return reply;
}

std::string RunDnsHelper(const std::string& executable, const std::string& host, Clock::time_point deadline)
{
    int pipeFds[2];
    // Duplicate above stderr so the spawn actions also work with closed stdio.
    // Both ends are close-on-exec, including while other queries spawn helpers.
    // pipe2 makes creation atomic with respect to concurrent exec.
    if (pipe2(pipeFds, O_CLOEXEC) != 0) {
        throw std::system_error(errno, std::generic_category(), "DNS pipe");
    }
    Fd readOriginal(pipeFds[0]);
    Fd writeOriginal(pipeFds[1]);
    Fd input(fcntl(readOriginal.Get(), F_DUPFD_CLOEXEC, MIN_HELPER_FD));
    Fd output(fcntl(writeOriginal.Get(), F_DUPFD_CLOEXEC, MIN_HELPER_FD));
    readOriginal.Close();
    writeOriginal.Close();
    SpawnActions actions;
    SpawnActions::Check(posix_spawn_file_actions_adddup2(actions.Get(), output.Get(), STDOUT_FILENO));
    SpawnActions::Check(posix_spawn_file_actions_addclose(actions.Get(), output.Get()));
    char* argv[] = {const_cast<char*>(executable.c_str()), const_cast<char*>(host.c_str()), nullptr};
    pid_t pid = -1;
    SpawnActions::Check(posix_spawn(&pid, executable.c_str(), actions.Get(), nullptr, argv, environ));
    Child child(pid);
    output.Close();
    return ReadHelperReply(input, child, deadline);
}

std::vector<boost::asio::ip::tcp::endpoint> ParseHelperReply(const std::string& reply, unsigned short number)
{
    boost::system::error_code error;
    std::vector<boost::asio::ip::tcp::endpoint> endpoints;
    size_t offset = 0;
    while (offset < reply.size()) {
        const auto end = reply.find('\n', offset);
        if (end == std::string::npos || endpoints.size() >= MAX_RESOLVED_ADDRESSES) {
            throw std::runtime_error("Invalid DNS helper reply.");
        }
        const auto address = boost::asio::ip::make_address(reply.substr(offset, end - offset), error);
        if (error) {
            throw std::runtime_error("Invalid DNS helper address.");
        }
        endpoints.emplace_back(address, number);
        offset = end + 1;
    }
    if (endpoints.empty()) {
        throw std::runtime_error("HTTP service discovery resolved no addresses.");
    }
    return endpoints;
}
} // namespace

std::vector<boost::asio::ip::tcp::endpoint> ResolveHttpEndpoints(const std::string& host, const std::string& port,
                                                                 Clock::time_point deadline)
{
    RemainingMs(deadline);
    const auto number = static_cast<unsigned short>(std::stoul(port));
    boost::system::error_code error;
    const auto numeric = boost::asio::ip::make_address(host, error);
    if (!error) {
        return {{numeric, number}};
    }

    Dl_info location{};
    if (!dladdr(reinterpret_cast<const void*>(&ResolveHttpEndpoints), &location) || !location.dli_fname) {
        throw std::runtime_error("Cannot locate the HTTP DNS helper.");
    }
    const auto executable =
        (std::filesystem::path(location.dli_fname).parent_path() / "ibmw_service_dns_helper").string();
    const auto reply = RunDnsHelper(executable, host, deadline);
    auto endpoints = ParseHelperReply(reply, number);
    RemainingMs(deadline);
    return endpoints;
}
} // namespace ibmw::discovery
