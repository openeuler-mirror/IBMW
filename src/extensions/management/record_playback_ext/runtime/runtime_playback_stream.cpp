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

#include "record_playback_ext/runtime/runtime_playback_stream.h"
#include "engine/runtime_graph/runtime_directory.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/exception.h"
#include "record_playback_ext/runtime/runtime_protocol.h"
#include "record_playback_ext/storage/bag_reader_util.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

using PlaybackWireHeader = RuntimeStreamHeader;
using PlaybackTerminalHeader = RuntimeTerminalHeader;

enum class ReceiveStatus {
    RECEIVE_OK,
    CLOSED,
    TRUNCATED,
    RECEIVE_ERROR,
};

uint64_t HostToNetwork64(uint64_t value)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    constexpr unsigned halfBits = 32;
    return (static_cast<uint64_t>(htonl(static_cast<uint32_t>(value))) << halfBits) |
           htonl(static_cast<uint32_t>(value >> halfBits));
#else
    return value;
#endif
}

uint64_t NetworkToHost64(uint64_t value)
{
    return HostToNetwork64(value);
}

sockaddr_un MakeSocketAddress(const std::string& path)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    MW_ASSERT(path.size() < sizeof(address.sun_path), "Runtime playback socket path is too long: '{}'.", path);
    std::copy_n(path.c_str(), path.size() + 1, address.sun_path);
    return address;
}

bool SendAll(int fd, const void* data, size_t size)
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t written = ::send(fd, bytes + offset, size - offset, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        offset += static_cast<size_t>(written);
    }
    return true;
}

ReceiveStatus ReceiveAll(int fd, void* data, size_t size)
{
    auto* bytes = static_cast<uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t received = ::recv(fd, bytes + offset, size - offset, 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        if (received < 0) {
            return ReceiveStatus::RECEIVE_ERROR;
        }
        if (received == 0) {
            return offset == 0 ? ReceiveStatus::CLOSED : ReceiveStatus::TRUNCATED;
        }
        offset += static_cast<size_t>(received);
    }
    return ReceiveStatus::RECEIVE_OK;
}

void RequireReceive(ReceiveStatus status, std::string_view description)
{
    MW_ASSERT(status == ReceiveStatus::RECEIVE_OK, "Runtime playback {} receive failed: {}.", description,
              status == ReceiveStatus::RECEIVE_ERROR
                  ? std::strerror(errno)
                  : (status == ReceiveStatus::TRUNCATED ? "stream ended with a partial frame"
                                                        : "stream closed unexpectedly"));
}

bool SendMessage(int fd, const ibmw::transport::SerializedMessage& message)
{
    MW_ASSERT(message.payload != nullptr, "Playback payload cannot be null.");
    const nlohmann::json metadata{
        {"source_id", message.identity.source_id},        {"publisher_id", message.identity.publisher_id},
        {"sequence", message.identity.sequence},          {"publish_timestamp", message.publish_timestamp},
        {"receive_timestamp", message.receive_timestamp}, {"source_driver", message.source_driver}};
    const std::string headerJson = metadata.dump();
    const std::string payload = message.payload->JoinToString();
    MW_ASSERT(headerJson.size() <= kRuntimeMaxStreamHeader, "Runtime playback header is too large.");
    MW_ASSERT(payload.size() <= kRuntimeMaxStreamPayload, "Runtime playback payload is too large.");
    PlaybackWireHeader header{.magic = htonl(kRuntimePlaybackMagic),
                              .protocol_version = htonl(kRuntimeProtocolVersion),
                              .json_size = htonl(static_cast<uint32_t>(headerJson.size())),
                              .reserved = 0,
                              .payload_size = HostToNetwork64(payload.size())};
    return SendAll(fd, &header, sizeof(header)) && SendAll(fd, headerJson.data(), headerJson.size()) &&
           SendAll(fd, payload.data(), payload.size());
}

std::optional<ibmw::transport::SerializedMessage> ReceiveMessage(int fd, const TopicAdvertisement& advertisement,
                                                                 bool& cleanEnd)
{
    cleanEnd = false;
    PlaybackWireHeader wire{};
    const auto headerStatus = ReceiveAll(fd, &wire, sizeof(wire));
    if (headerStatus == ReceiveStatus::CLOSED) {
        cleanEnd = true;
        return std::nullopt;
    }
    RequireReceive(headerStatus, "frame header");
    const uint32_t magic = ntohl(wire.magic);
    const uint32_t protocolVersion = ntohl(wire.protocol_version);
    const uint32_t jsonSize = ntohl(wire.json_size);
    const uint64_t payloadSize = NetworkToHost64(wire.payload_size);
    MW_ASSERT(magic == kRuntimePlaybackMagic, "Invalid Runtime playback stream magic.");
    MW_ASSERT(protocolVersion == kRuntimeProtocolVersion, "Unsupported Runtime playback stream protocol version {}.",
              protocolVersion);
    MW_ASSERT(wire.reserved == 0, "Runtime playback stream reserved field is nonzero.");
    MW_ASSERT(jsonSize <= kRuntimeMaxStreamHeader, "Runtime playback header is too large.");
    MW_ASSERT(payloadSize <= kRuntimeMaxStreamPayload, "Runtime playback payload is too large.");

    std::string jsonData(jsonSize, '\0');
    std::vector<uint8_t> payload(static_cast<size_t>(payloadSize));
    RequireReceive(ReceiveAll(fd, jsonData.data(), jsonData.size()), "metadata");
    RequireReceive(ReceiveAll(fd, payload.data(), payload.size()), "payload");
    const auto metadata = nlohmann::json::parse(jsonData);
    return ibmw::transport::SerializedMessage{
        .topic = advertisement.topic,
        .identity = {.source_id = metadata.at("source_id").get<std::string>(),
                     .publisher_id = metadata.at("publisher_id").get<std::string>(),
                     .sequence = metadata.at("sequence").get<uint64_t>()},
        .publish_timestamp = metadata.at("publish_timestamp").get<uint64_t>(),
        .receive_timestamp = metadata.at("receive_timestamp").get<uint64_t>(),
        .source_driver = metadata.at("source_driver").get<std::string>(),
        .payload = MakeOwnedPayload(std::move(payload))};
}

bool SendTerminal(int fd, bool ok, uint64_t messageCount, std::string_view error)
{
    const std::string jsonData = nlohmann::json{{"ok", ok}, {"message_count", messageCount}, {"error", error}}.dump();
    MW_ASSERT(jsonData.size() <= kRuntimeMaxStreamHeader, "Runtime playback terminal frame is too large.");
    PlaybackTerminalHeader header{.magic = htonl(kRuntimePlaybackTerminalMagic),
                                  .protocol_version = htonl(kRuntimeProtocolVersion),
                                  .json_size = htonl(static_cast<uint32_t>(jsonData.size())),
                                  .reserved = 0};
    return SendAll(fd, &header, sizeof(header)) && SendAll(fd, jsonData.data(), jsonData.size());
}

void ReceiveTerminal(int fd)
{
    PlaybackTerminalHeader wire{};
    RequireReceive(ReceiveAll(fd, &wire, sizeof(wire)), "terminal header");
    const uint32_t magic = ntohl(wire.magic);
    const uint32_t protocolVersion = ntohl(wire.protocol_version);
    const uint32_t jsonSize = ntohl(wire.json_size);
    MW_ASSERT(magic == kRuntimePlaybackTerminalMagic, "Invalid Runtime playback terminal magic.");
    MW_ASSERT(protocolVersion == kRuntimeProtocolVersion, "Unsupported Runtime playback terminal protocol version {}.",
              protocolVersion);
    MW_ASSERT(wire.reserved == 0, "Runtime playback terminal reserved field is nonzero.");
    MW_ASSERT(jsonSize <= kRuntimeMaxStreamHeader, "Runtime playback terminal frame is too large.");
    std::string jsonData(jsonSize, '\0');
    RequireReceive(ReceiveAll(fd, jsonData.data(), jsonData.size()), "terminal body");
    const auto terminal = nlohmann::json::parse(jsonData);
    MW_ASSERT(terminal.at("ok").get<bool>(), "Runtime playback failed after {} message(s): {}.",
              terminal.value("message_count", 0ull), terminal.value("error", "unspecified Runtime playback failure"));
}

} // namespace

struct RuntimePlaybackServer::Session {
    std::filesystem::path socketPath;
    TopicAdvertisement advertisement;
    MessageHandler messageHandler;
    std::atomic<bool> stopping{false};
    // Set when the stream thread is done; the server then joins it.
    std::atomic<bool> finished{false};
    std::atomic<int> serverFd{-1};
    // Guards clientFd so Stop never shuts down a closed and reused number.
    std::mutex clientMutex;
    int clientFd = -1;
    std::thread streamThread;

    void Start()
    {
        std::filesystem::remove(socketPath);
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        MW_ASSERT(fd >= 0, "Failed to create Runtime playback socket.");
        serverFd = fd;
        // Linux creates the socket file with this mode, so it is never more open
        // than 0600; the permissions below cover other systems.
        static_cast<void>(::fchmod(fd, S_IRUSR | S_IWUSR));
        const auto address = MakeSocketAddress(socketPath.string());
        MW_ASSERT(::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
                  "Failed to bind Runtime playback socket '{}': {}.", socketPath.string(), std::strerror(errno));
        std::filesystem::permissions(socketPath,
                                     std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace);
        MW_ASSERT(::listen(fd, 1) == 0, "Failed to listen on Runtime playback socket.");
        // The listening fd is only closed after the thread is joined, so the
        // thread never accepts on a reused number.
        streamThread = std::thread([this, fd] {
            Stream(fd);
            finished = true;
        });
    }

    void Stream(int listenFd)
    {
        const int accepted = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (accepted < 0) {
            return;
        }
        {
            std::lock_guard lock(clientMutex);
            if (stopping.load()) {
                ::close(accepted);
                return;
            }
            clientFd = accepted;
        }
        try {
            RequireSameUid(accepted);
            ConfigureRuntimeSocket(accepted);
        } catch (...) {
            CloseClient(accepted);
            return;
        }
        bool ok = true;
        uint64_t messageCount = 0;
        std::string terminalError;
        try {
            while (!stopping.load()) {
                bool cleanEnd = false;
                auto message = ReceiveMessage(accepted, advertisement, cleanEnd);
                if (!message) {
                    MW_ASSERT(cleanEnd || stopping.load(), "Runtime playback stream ended without a complete frame.");
                    break;
                }
                messageHandler(advertisement, std::move(*message));
                ++messageCount;
            }
        } catch (const std::exception& error) {
            ok = false;
            terminalError = error.what();
        } catch (...) {
            ok = false;
            terminalError = "unknown Runtime playback error";
        }
        static_cast<void>(SendTerminal(accepted, ok, messageCount, terminalError));
        ::shutdown(accepted, SHUT_RDWR);
        CloseClient(accepted);
    }

    void CloseClient(int fd)
    {
        std::lock_guard lock(clientMutex);
        clientFd = -1;
        ::close(fd);
    }

    void Stop()
    {
        if (stopping.exchange(true)) {
            return;
        }
        const int listenFd = serverFd.exchange(-1);
        if (listenFd >= 0) {
            ::shutdown(listenFd, SHUT_RDWR); // wakes a pending accept
        }
        {
            std::lock_guard lock(clientMutex);
            if (clientFd >= 0) {
                ::shutdown(clientFd, SHUT_RDWR);
            }
        }
        if (streamThread.joinable()) {
            streamThread.join();
        }
        if (listenFd >= 0) {
            ::close(listenFd);
        }
        std::filesystem::remove(socketPath);
    }

    ~Session() { Stop(); }
};

RuntimePlaybackServer::RuntimePlaybackServer(std::string runtimeId, std::filesystem::path socketDirectory,
                                             MessageHandler messageHandler)
    : runtime_id_(std::move(runtimeId)),
      socket_directory_(ibmw::extension::RuntimeRegistryDirectory(socketDirectory)),
      message_handler_(std::move(messageHandler))
{
    MW_ASSERT(message_handler_, "Runtime playback handler cannot be empty.");
}

RuntimePlaybackServer::~RuntimePlaybackServer()
{
    Shutdown();
}

void RuntimePlaybackServer::Start()
{
    bool expected = false;
    MW_ASSERT(started_.compare_exchange_strong(expected, true), "Runtime playback server is already started.");
    // Creates the private socket directories, or checks that they are private.
    static_cast<void>(ibmw::runtime::core::runtime_graph::OpenRuntimeDirectory(socket_directory_.parent_path(), true));
    static_cast<void>(ibmw::runtime::core::runtime_graph::OpenRuntimeDirectory(socket_directory_, true));
}

TapSessionDescriptor RuntimePlaybackServer::StartSession(const TopicAdvertisement& advertisement)
{
    MW_ASSERT(started_.load(), "Runtime playback server is not started.");
    MW_ASSERT(advertisement.runtime_id == runtime_id_, "Playback request runtime '{}' does not match '{}'.",
              advertisement.runtime_id, runtime_id_);
    // Counting, starting and adding under one lock keeps concurrent requests
    // within the limit. An ended session stays until StopSession so its id
    // remains valid, but its thread is joined here.
    std::lock_guard lock(sessions_mutex_);
    size_t activeSessions = 0;
    for (auto& [sessionId, session] : sessions_) {
        static_cast<void>(sessionId);
        if (!session->finished.load()) {
            ++activeSessions;
        } else if (session->streamThread.joinable()) {
            session->streamThread.join();
        }
    }
    MW_ASSERT(activeSessions < kMaxActiveSessions, "Runtime playback already has {} active sessions.", activeSessions);
    const uint64_t numericId = next_session_id_++;
    const std::string id = runtime_id_ + "-play-" + std::to_string(numericId);
    auto session = std::make_shared<Session>();
    session->socketPath =
        socket_directory_ / ("play-" + std::to_string(::getpid()) + "-" + std::to_string(numericId) + ".sock");
    session->advertisement = advertisement;
    session->messageHandler = message_handler_;
    session->Start();
    sessions_.emplace(id, session);
    return {.session_id = id, .stream_socket = session->socketPath.string()};
}

bool RuntimePlaybackServer::StopSession(std::string_view sessionId)
{
    std::shared_ptr<Session> session;
    {
        std::lock_guard lock(sessions_mutex_);
        const auto found = sessions_.find(std::string(sessionId));
        if (found == sessions_.end()) {
            return false;
        }
        session = std::move(found->second);
        sessions_.erase(found);
    }
    session->Stop();
    return true;
}

void RuntimePlaybackServer::Shutdown()
{
    if (!started_.exchange(false)) {
        return;
    }
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions;
    {
        std::lock_guard lock(sessions_mutex_);
        sessions.swap(sessions_);
    }
    for (auto& [id, session] : sessions) {
        static_cast<void>(id);
        session->Stop();
    }
}

UnixRuntimePlaybackClient::UnixRuntimePlaybackClient(std::string controlSocket)
    : agent_client_(std::move(controlSocket))
{}

UnixRuntimePlaybackClient::~UnixRuntimePlaybackClient()
{
    try {
        Stop();
    } catch (...) {
        // A destructor must not throw; stopping is best effort.
    }
}

void UnixRuntimePlaybackClient::Start(const TopicAdvertisement& advertisement)
{
    MW_ASSERT(stream_fd_.load() < 0, "Runtime playback client is already started.");
    const auto session = agent_client_.StartPlayback(advertisement.topic.topic, advertisement.publisher_id);
    session_id_ = session.session_id;
    try {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        MW_ASSERT(fd >= 0, "Failed to create Runtime playback client socket.");
        stream_fd_ = fd;
        const auto address = MakeSocketAddress(session.stream_socket);
        MW_ASSERT(::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
                  "Failed to connect Runtime playback stream '{}': {}.", session.stream_socket, std::strerror(errno));
        RequireSameUid(fd);
        ConfigureRuntimeSocket(fd);
    } catch (...) {
        const int fd = stream_fd_.exchange(-1);
        if (fd >= 0) {
            ::close(fd);
        }
        try {
            static_cast<void>(agent_client_.StopPlayback(session_id_));
        } catch (...) {
            // The agent may already be gone; the local side is closed anyway.
        }
        session_id_.clear();
        throw;
    }
}

void UnixRuntimePlaybackClient::Publish(const ibmw::transport::SerializedMessage& message)
{
    const int fd = stream_fd_.load();
    MW_ASSERT(fd >= 0, "Runtime playback client is not started.");
    MW_ASSERT(SendMessage(fd, message), "Runtime playback stream was closed.");
}

void UnixRuntimePlaybackClient::Stop()
{
    const int fd = stream_fd_.exchange(-1);
    if (fd < 0) {
        return;
    }
    std::exception_ptr error;
    ::shutdown(fd, SHUT_WR);
    try {
        ReceiveTerminal(fd);
    } catch (...) {
        error = std::current_exception();
    }
    ::close(fd);
    if (!session_id_.empty()) {
        try {
            static_cast<void>(agent_client_.StopPlayback(session_id_));
        } catch (...) {
            if (!error) {
                error = std::current_exception();
            }
        }
        session_id_.clear();
    }
    if (error) {
        std::rethrow_exception(error);
    }
}

} // namespace ibmw::extensions::record_playback_extension
