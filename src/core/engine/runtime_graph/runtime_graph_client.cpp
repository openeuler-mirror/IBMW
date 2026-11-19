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

#include "engine/runtime_graph/runtime_graph_client.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/exception.h"
#include "engine/runtime_graph/module_lifecycle.h"
#include "engine/runtime_graph/runtime_protocol.h"

namespace ibmw::runtime::core::runtime_graph {

namespace {

sockaddr_un MakeSocketAddress(const std::string& path)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    MW_ASSERT(path.size() < sizeof(address.sun_path), "Runtime Agent socket path is too long: '{}'.", path);
    std::copy_n(path.c_str(), path.size() + 1, address.sun_path);
    return address;
}

void SendRequest(int fd, const std::string& request)
{
    size_t offset = 0;
    while (offset < request.size()) {
        const ssize_t written = ::send(fd, request.data() + offset, request.size() - offset, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        MW_ASSERT(written > 0, "Failed to send Runtime Agent request: {}.", std::strerror(errno));
        offset += static_cast<size_t>(written);
    }
}

// Reads until the first line break or the size limit.
std::string ReceiveResponse(int fd)
{
    constexpr size_t recvBufferSize = 4096;
    std::string responseData;
    std::array<char, recvBufferSize> buffer{};
    while (responseData.find('\n') == std::string::npos && responseData.size() < kRuntimeMaxControlMessage) {
        const ssize_t received = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        MW_ASSERT(received >= 0, "Failed to receive Runtime Agent response: {}.", std::strerror(errno));
        MW_ASSERT(received > 0, "Runtime Agent closed without a response.");
        responseData.append(buffer.data(), static_cast<size_t>(received));
    }
    return responseData;
}

} // namespace

std::vector<TopicAdvertisement> RuntimeGraphAgentClient::ListTopics() const
{
    std::vector<TopicAdvertisement> result;
    for (const auto& item : Call("ListTopics")) {
        result.emplace_back(TopicAdvertisementFromJson(item));
    }
    return result;
}

std::vector<ibmw::extension::ModuleLifecycleStatus> RuntimeGraphAgentClient::ListModuleLifecycle() const
{
    const auto response = Call("ListModuleLifecycle");
    MW_ASSERT(response.is_array(), "Invalid module lifecycle response: expected an array.");
    std::vector<ibmw::extension::ModuleLifecycleStatus> result;
    result.reserve(response.size());
    for (const auto& item : response) {
        result.push_back(ModuleLifecycleStatusFromJson(item));
    }
    return result;
}

TopicAdvertisement RuntimeGraphAgentClient::GetTopicDescriptor(std::string_view topic,
                                                               std::string_view publisherId) const
{
    return TopicAdvertisementFromJson(Call("GetTopicDescriptor", {{"topic", topic}, {"publisher_id", publisherId}}));
}

TapSessionDescriptor RuntimeGraphAgentClient::StartTap(std::string_view topic, std::string_view publisherId) const
{
    const auto result = Call("StartTap", {{"topic", topic}, {"publisher_id", publisherId}});
    return TapSessionDescriptor{.session_id = result.at("session_id").get<std::string>(),
                                .stream_socket = result.at("stream_socket").get<std::string>()};
}

bool RuntimeGraphAgentClient::StopTap(std::string_view sessionId) const
{
    return Call("StopTap", {{"session_id", sessionId}}).at("stopped").get<bool>();
}

TapSessionDescriptor RuntimeGraphAgentClient::StartPlayback(std::string_view topic, std::string_view subscriberId) const
{
    const auto result = Call("StartPlayback", {{"topic", topic}, {"publisher_id", subscriberId}});
    return TapSessionDescriptor{.session_id = result.at("session_id").get<std::string>(),
                                .stream_socket = result.at("stream_socket").get<std::string>()};
}

bool RuntimeGraphAgentClient::StopPlayback(std::string_view sessionId) const
{
    return Call("StopPlayback", {{"session_id", sessionId}}).at("stopped").get<bool>();
}

nlohmann::json RuntimeGraphAgentClient::Call(std::string_view method, nlohmann::json params) const
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    MW_ASSERT(fd >= 0, "Failed to create Runtime Agent client socket.");
    struct SocketGuard {
        int fd;
        ~SocketGuard() { ::close(fd); }
    } guard{fd};

    const auto address = MakeSocketAddress(control_socket_);
    MW_ASSERT(::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
              "Failed to connect Runtime Agent '{}': {}.", control_socket_, std::strerror(errno));
    RequireSameUid(fd);
    ConfigureRuntimeSocket(fd);
    constexpr int kRequestId = 1; // one request per connection
    const std::string request = nlohmann::json{{"protocol_version", kRuntimeProtocolVersion},
                                               {"id", kRequestId},
                                               {"method", method},
                                               {"params", std::move(params)}}
                                    .dump() +
                                "\n";
    SendRequest(fd, request);
    const std::string responseData = ReceiveResponse(fd);
    MW_ASSERT(!responseData.empty() && responseData.size() < kRuntimeMaxControlMessage,
              "Invalid Runtime Agent response size.");
    const auto response = nlohmann::json::parse(responseData);
    MW_ASSERT(response.value("protocol_version", 0u) == kRuntimeProtocolVersion,
              "Unsupported Runtime Agent response protocol version.");
    MW_ASSERT(response.value("ok", false), "Runtime Agent request '{}' failed: {}.", method,
              response.value("error", "unknown error"));
    MW_ASSERT(response.value("id", nlohmann::json()) == kRequestId, "Runtime Agent answered another request than '{}'.",
              method);
    return response.at("result");
}

} // namespace ibmw::runtime::core::runtime_graph
