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

#include "dma_data_manager/qdma_streams.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>
#include <csignal>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
volatile sig_atomic_t g_interrupted = 0;
void SignalHandler(int)
{
    g_interrupted = 1;
}
std::string ReadCommand(int fd)
{
    std::string line;
    char c;
    while (line.size() < 128 && ::read(fd, &c, 1) == 1) {
        if (c == '\n') {
            return line;
        }
        line += c;
    }
    throw std::runtime_error("incomplete or oversized control command");
}
void Reply(int fd, const std::string& message)
{
    const auto text = message + "\n";
    size_t offset = 0;
    while (offset < text.size()) {
        const auto written = ::send(fd, text.data() + offset, text.size() - offset, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            break;
        }
        offset += static_cast<size_t>(written);
    }
}
struct ManagerOptions {
    std::string config, brokerSocket, controlSocket;
};

void AssignOption(ManagerOptions& options, const std::string& option, const char* value)
{
    if (option == "--config") {
        options.config = value;
        return;
    }
    if (option == "--broker-socket") {
        options.brokerSocket = value;
        return;
    }
    if (option == "--control-socket") {
        options.controlSocket = value;
        return;
    }
    throw std::runtime_error("unknown option: " + option);
}

ManagerOptions ParseOptions(int argc, char** argv)
{
    ManagerOptions options;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) {
            throw std::runtime_error("missing option value");
        }
        AssignOption(options, argv[i], argv[i + 1]);
    }
    if (options.config.empty() || options.brokerSocket.empty() || options.controlSocket.empty()) {
        throw std::runtime_error("usage: dma-data-manager --config file --broker-socket path --control-socket path");
    }
    return options;
}

void OpenControlSocket(const std::string& controlSocket, int& listener, bool& socketBound)
{
    sockaddr_un address{};
    if (controlSocket.size() >= sizeof(address.sun_path)) {
        throw std::runtime_error("control socket path too long");
    }
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, controlSocket.c_str(), controlSocket.size() + 1);
    listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener < 0 || ::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        throw std::runtime_error("cannot create exclusive manager socket: " + std::string(std::strerror(errno)));
    }
    socketBound = true;
    if (::listen(listener, 8) < 0) {
        throw std::runtime_error("cannot listen on manager socket: " + std::string(std::strerror(errno)));
    }
}

void ApplyControlCommand(const std::string& command, dma_data_manager::QdmaStreams& streams, bool& active)
{
    if (command == "START") {
        streams.Start();
        return;
    }
    if (command == "STOP") {
        streams.Stop();
        return;
    }
    if (command == "SHUTDOWN") {
        if (streams.Running()) {
            throw std::runtime_error("STOP before SHUTDOWN");
        }
        streams.Close();
        active = false;
        return;
    }
    if (command != "STATUS") {
        throw std::runtime_error("unknown manager command");
    }
}

void HandleControlClient(int client, dma_data_manager::QdmaStreams& streams, bool& active)
{
    timeval timeout{5, 0};
    (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    try {
        ucred peer{};
        socklen_t size = sizeof(peer);
        if (::getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0 || peer.uid != ::geteuid()) {
            throw std::runtime_error("manager owner uid required");
        }
        const auto command = ReadCommand(client);
        ApplyControlCommand(command, streams, active);
        const auto status = streams.Status();
        std::cout << command << " " << status << std::endl;
        Reply(client, status);
    } catch (const std::exception& error) {
        Reply(client, std::string("ERR ") + error.what());
    }
}

void ServeControlSocket(int listener, dma_data_manager::QdmaStreams& streams)
{
    bool active = true;
    while (active) {
        // SIGTERM never substitutes for the OFF/STOP/UNBIND handshake.
        if (g_interrupted) {
            std::cerr << "CONTROL_REQUIRED: confirm FPGA OFF, then STOP and SHUTDOWN" << std::endl;
            g_interrupted = 0;
        }
        pollfd ready{listener, POLLIN, 0};
        const int event = ::poll(&ready, 1, 200);
        if (event < 0 && errno == EINTR) {
            continue;
        }
        if (event < 0) {
            throw std::runtime_error("manager poll failed");
        }
        if (!event) {
            continue;
        }
        const int client = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            continue;
        }
        HandleControlClient(client, streams, active);
        ::close(client);
    }
}
} // namespace

int main(int argc, char** argv)
{
    ManagerOptions options;
    int listener = -1;
    bool socketBound = false;
    try {
        options = ParseOptions(argc, argv);
        OpenControlSocket(options.controlSocket, listener, socketBound);
        dma_data_manager::QdmaStreams streams(options.brokerSocket, dma_data_manager::LoadStreamConfig(options.config));
        std::signal(SIGINT, SignalHandler);
        std::signal(SIGTERM, SignalHandler);
        std::cout << "MANAGER_READY pid=" << ::getpid() << " " << streams.Status() << std::endl;
        ServeControlSocket(listener, streams);
        ::close(listener);
        listener = -1;
        ::unlink(options.controlSocket.c_str());
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ERROR " << error.what() << std::endl;
        if (listener >= 0) {
            ::close(listener);
        }
        if (socketBound) {
            ::unlink(options.controlSocket.c_str());
        }
        return 1;
    }
}
