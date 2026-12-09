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

#include "dma_broker/internal/ipc/ipc_client.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

namespace dma_broker {
IpcClient::IpcClient(std::string socketPath) noexcept : socketPath_(std::move(socketPath)) {}

namespace {
std::string ReadResponseLine(int fd, std::string& error) noexcept
{
    std::string response;
    char buffer[256]{};
    while (true) {
        const auto bytes = ::read(fd, buffer, sizeof(buffer));
        if (bytes < 0) {
            error = std::strerror(errno);
            return {};
        }
        if (bytes == 0) {
            break;
        }
        response.append(buffer, static_cast<size_t>(bytes));
        if (!response.empty() && response.back() == '\n') {
            break;
        }
    }
    return response;
}
} // namespace

std::string IpcClient::Request(const std::string& message, std::string& error) const noexcept
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        error = std::strerror(errno);
        return {};
    }

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socketPath_.size() >= sizeof(address.sun_path)) {
        error = "socket path is too long";
        ::close(fd);
        return {};
    }
    std::strncpy(address.sun_path, socketPath_.c_str(), sizeof(address.sun_path) - 1U);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        error = std::strerror(errno);
        ::close(fd);
        return {};
    }

    std::string requestLine = message;
    if (requestLine.empty() || requestLine.back() != '\n') {
        requestLine.push_back('\n');
    }

    const auto* cursor = requestLine.data();
    auto remaining = requestLine.size();
    while (remaining > 0U) {
        const auto written = ::write(fd, cursor, remaining);
        if (written <= 0) {
            error = std::strerror(errno);
            ::close(fd);
            return {};
        }
        cursor += written;
        remaining -= static_cast<size_t>(written);
    }

    auto response = ReadResponseLine(fd, error);
    ::close(fd);
    return response;
}

IpcConnection::IpcConnection(std::string socketPath, const std::string& initialLine) noexcept
    : socketPath_(std::move(socketPath))
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        error_ = std::strerror(errno);
        return;
    }

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socketPath_.size() >= sizeof(address.sun_path)) {
        error_ = "socket path is too long";
        ::close(fd);
        return;
    }
    std::strncpy(address.sun_path, socketPath_.c_str(), sizeof(address.sun_path) - 1U);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        error_ = std::strerror(errno);
        ::close(fd);
        return;
    }

    std::string line = initialLine;
    if (line.empty() || line.back() != '\n') {
        line.push_back('\n');
    }
    const char* cursor = line.data();
    auto remaining = line.size();
    while (remaining > 0U) {
        const auto written = ::write(fd, cursor, remaining);
        if (written <= 0) {
            error_ = std::strerror(errno);
            ::close(fd);
            return;
        }
        cursor += written;
        remaining -= static_cast<size_t>(written);
    }

    fd_ = fd;
}

IpcConnection::~IpcConnection() noexcept
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool IpcConnection::IsOpen() const noexcept
{
    return fd_ >= 0;
}

const std::string& IpcConnection::Error() const noexcept
{
    return error_;
}

} // namespace dma_broker
