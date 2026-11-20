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

#include "engine/topic_io/runtime_tap_stream.h"
#include "engine/runtime_graph/runtime_directory.h"

#include <array>
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>
#include <vector>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/exception.h"
#include "base/time_util.h"
#include "engine/topic_io/serialized_payload.h"
#include "engine/runtime_graph/runtime_protocol.h"

namespace ibmw::runtime::core::topic_io {

using namespace ibmw::runtime::core::runtime_graph;

namespace {

constexpr size_t MAX_QUEUED_MESSAGES = 1024;
// Byte budget per session queue, so 1024 large frames cannot pin gigabytes
// behind a slow consumer. A single frame above the budget is still queued
// when the queue is empty, so oversized topics keep flowing.
constexpr size_t MAX_QUEUED_BYTES = 64u * 1024u * 1024u;
// Frames up to this size are allocated at once (no extra copies); larger
// declared sizes grow with the bytes actually received, so a peer cannot make
// us allocate 256 MiB with a 24-byte header.
constexpr size_t EAGER_PAYLOAD_ALLOC = 4u * 1024u * 1024u;

using TapWireHeader = RuntimeStreamHeader;

uint64_t HostToNetwork64(uint64_t value)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    constexpr int halfWordBits = 32;
    return (static_cast<uint64_t>(htonl(static_cast<uint32_t>(value))) << halfWordBits) |
           htonl(static_cast<uint32_t>(value >> halfWordBits));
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
    MW_ASSERT(path.size() < sizeof(address.sun_path), "Runtime tap socket path is too long: '{}'.", path);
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

enum class ReceiveStatus {
    RECEIVE_OK,
    END_OF_STREAM,
    TRUNCATED,
    RECEIVE_ERROR,
};

struct ReceiveResult {
    ReceiveStatus status = ReceiveStatus::RECEIVE_OK;
    int errorNumber = 0;
};

ReceiveResult ReceiveAll(int fd, void* data, size_t size)
{
    auto* bytes = static_cast<uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t received = ::recv(fd, bytes + offset, size - offset, 0);
        if (received > 0) {
            offset += static_cast<size_t>(received);
            continue;
        }
        if (received == 0) {
            return {.status = offset == 0 ? ReceiveStatus::END_OF_STREAM : ReceiveStatus::TRUNCATED};
        }
        if (errno == EINTR) {
            continue;
        }
        return {.status = ReceiveStatus::RECEIVE_ERROR, .errorNumber = errno};
    }
    return {};
}

ReceiveResult ReceivePayload(int fd, std::vector<uint8_t>& out, size_t size)
{
    if (size <= EAGER_PAYLOAD_ALLOC) {
        out.resize(size);
        return ReceiveAll(fd, out.data(), size);
    }
    out.clear();
    size_t received = 0;
    while (received < size) {
        // Geometric growth: total copying stays below 2x the payload.
        const size_t target = std::min(size, std::max(EAGER_PAYLOAD_ALLOC, received * 2));
        out.resize(target);
        const auto result = ReceiveAll(fd, out.data() + received, target - received);
        if (result.status != ReceiveStatus::RECEIVE_OK) {
            // EOF in the middle of a payload is a truncated frame.
            return result.status == ReceiveStatus::END_OF_STREAM ? ReceiveResult{.status = ReceiveStatus::TRUNCATED}
                                                                 : result;
        }
        received = target;
    }
    return {};
}

struct TopicFilterBits {
    size_t word;
    uint64_t mask;
};

TopicFilterBits TopicFilterBit(std::string_view topic, size_t words) noexcept
{
    const size_t hash = std::hash<std::string_view>{}(topic);
    return {(hash >> 6) % words, uint64_t{1} << (hash & 63)};
}

uint64_t ParseUint64(std::string_view value)
{
    uint64_t result = 0;
    const auto conversion = std::from_chars(value.data(), value.data() + value.size(), result);
    return conversion.ec == std::errc() ? result : 0;
}

std::shared_ptr<ibmw::util::BufferArrayView> MakeOwnedPayload(std::vector<uint8_t> bytes)
{
    auto storage = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
    auto* view = new ibmw::util::BufferArrayView(storage->data(), storage->size());
    return std::shared_ptr<ibmw::util::BufferArrayView>(
        view, [storage](const ibmw::util::BufferArrayView* ptr) { delete ptr; });
}

bool SendFrame(int fd, const nlohmann::json& metadata, std::string_view payload)
{
    const std::string headerJson = metadata.dump();
    MW_ASSERT(headerJson.size() <= kRuntimeMaxStreamHeader, "Runtime tap header is too large.");
    MW_ASSERT(payload.size() <= kRuntimeMaxStreamPayload, "Runtime tap payload is too large.");
    TapWireHeader header{.magic = htonl(kRuntimeTapMagic),
                         .protocol_version = htonl(kRuntimeProtocolVersion),
                         .json_size = htonl(static_cast<uint32_t>(headerJson.size())),
                         .reserved = 0,
                         .payload_size = HostToNetwork64(payload.size())};
    return SendAll(fd, &header, sizeof(header)) && SendAll(fd, headerJson.data(), headerJson.size()) &&
           SendAll(fd, payload.data(), payload.size());
}

bool SendMessage(int fd, const ibmw::transport::SerializedMessage& message, uint64_t droppedTotal)
{
    const nlohmann::json metadata{{"kind", "message"},
                                  {"source_id", message.identity.source_id},
                                  {"publisher_id", message.identity.publisher_id},
                                  {"sequence", message.identity.sequence},
                                  {"publish_timestamp", message.publish_timestamp},
                                  {"receive_timestamp", message.receive_timestamp},
                                  {"source_driver", message.source_driver},
                                  {"dropped_total", droppedTotal}};
    return SendFrame(fd, metadata, message.payload->JoinToString());
}

bool SendDroppedMessages(int fd, uint64_t droppedTotal)
{
    return SendFrame(fd, nlohmann::json{{"kind", "dropped"}, {"dropped_total", droppedTotal}}, {});
}

bool SendTerminal(int fd, uint64_t droppedTotal, std::string_view error)
{
    return SendFrame(
        fd,
        nlohmann::json{{"kind", "terminal"}, {"ok", error.empty()}, {"error", error}, {"dropped_total", droppedTotal}},
        {});
}

} // namespace

struct RuntimeTapServer::Session {
    std::string id;
    std::filesystem::path socketPath;
    TopicAdvertisement advertisement;
    std::atomic<bool> stopping{false};
    std::atomic<bool> accepting{true};
    std::atomic<int> serverFd{-1};
    std::atomic<int> clientFd{-1};
    std::mutex mutex;
    std::mutex stopMutex;
    std::condition_variable cv;
    std::deque<ibmw::transport::SerializedMessage> queue;
    size_t queuedBytes = 0;
    uint64_t droppedTotal = 0;
    uint64_t reportedDroppedTotal = 0;
    std::string streamError;
    std::thread streamThread;

    void Fail(std::string error)
    {
        {
            std::lock_guard lock(mutex);
            if (streamError.empty()) {
                streamError = std::move(error);
            }
            accepting = false;
        }
        cv.notify_all();
    }

    void Start()
    {
        std::filesystem::remove(socketPath);
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        MW_ASSERT(fd >= 0, "Failed to create Runtime tap socket.");
        serverFd = fd;
        const auto address = MakeSocketAddress(socketPath.string());
        MW_ASSERT(::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
                  "Failed to bind Runtime tap socket '{}': {}.", socketPath.string(), std::strerror(errno));
        std::filesystem::permissions(socketPath,
                                     std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace);
        MW_ASSERT(::listen(fd, 1) == 0, "Failed to listen on Runtime tap socket.");

        streamThread = std::thread([this] { RunStream(); });
    }

    struct StreamStep {
        std::optional<ibmw::transport::SerializedMessage> message;
        uint64_t droppedToReport = 0;
        uint64_t finalDroppedTotal = 0;
        std::string terminalError;
        bool finish = false;
    };

    // Waits for the next message, drop report or end of the stream.
    StreamStep NextStreamStep()
    {
        StreamStep step;
        std::unique_lock lock(mutex);
        cv.wait(lock, [this] {
            return stopping.load() || !streamError.empty() || !queue.empty() || droppedTotal != reportedDroppedTotal;
        });
        if (droppedTotal != reportedDroppedTotal) {
            reportedDroppedTotal = droppedTotal;
            step.droppedToReport = reportedDroppedTotal;
        }
        if (!queue.empty()) {
            step.message.emplace(std::move(queue.front()));
            queue.pop_front();
            queuedBytes -= std::min(queuedBytes, step.message->PayloadSize());
        } else if ((stopping.load() || !streamError.empty()) && droppedTotal == reportedDroppedTotal) {
            step.finish = true;
            step.finalDroppedTotal = droppedTotal;
            step.terminalError = streamError;
        }
        return step;
    }

    // Returns false when the stream is over.
    bool SendStreamStep(int accepted, const StreamStep& step)
    {
        if (step.droppedToReport != 0 && !SendDroppedMessages(accepted, step.droppedToReport)) {
            if (!stopping.load()) {
                Fail("Runtime tap '" + id + "' could not report " + std::to_string(step.droppedToReport) +
                     " dropped message(s).");
            }
            return false;
        }
        if (step.message && !SendMessage(accepted, *step.message, reportedDroppedTotal)) {
            if (!stopping.load()) {
                Fail("Runtime tap '" + id + "' stream send failed.");
            }
            return false;
        }
        if (!step.finish) {
            return true;
        }
        if (!SendTerminal(accepted, step.finalDroppedTotal, step.terminalError)) {
            if (!stopping.load()) {
                Fail("Runtime tap '" + id + "' failed to send its terminal status.");
            }
        }
        return false;
    }

    void FailStream(int accepted, std::string error)
    {
        Fail(std::move(error));
        if (accepted < 0) {
            return;
        }
        std::string failure;
        uint64_t finalDroppedTotal = 0;
        {
            std::lock_guard lock(mutex);
            failure = streamError;
            finalDroppedTotal = droppedTotal;
        }
        static_cast<void>(SendTerminal(accepted, finalDroppedTotal, failure));
    }

    void RunStream()
    {
        int accepted = -1;
        try {
            accepted = ::accept4(serverFd.load(), nullptr, nullptr, SOCK_CLOEXEC);
            if (accepted < 0) {
                if (!stopping.load()) {
                    Fail("Runtime tap '" + id + "' failed to accept a client: " + std::strerror(errno));
                }
                return;
            }
            clientFd = accepted;
            RequireSameUid(accepted);
            ConfigureRuntimeSocket(accepted);
            if (stopping.load()) {
                ::shutdown(accepted, SHUT_RDWR);
            }
            while (SendStreamStep(accepted, NextStreamStep())) {
            }
        } catch (const std::exception& error) {
            FailStream(accepted, "Runtime tap '" + id + "' stream failed: " + error.what());
        } catch (...) {
            FailStream(accepted, "Runtime tap '" + id + "' stream failed unexpectedly.");
        }
        accepting = false;
        if (accepted >= 0) {
            ::shutdown(accepted, SHUT_RDWR);
            ::close(accepted);
        }
        clientFd = -1;
    }

    // Copies the frame in the session's format (reusing the previous copy when
    // the format repeats) and queues it; a failure stops only this session.
    void Capture(ibmw::extension::MessageView& frame, const std::string& runtimeId, const std::string& publisherId,
                 std::string_view& cachedFormat, std::shared_ptr<ibmw::util::BufferArrayView>& payload)
    {
        try {
            const auto& format = advertisement.topic.serialization_type;
            if (!payload || cachedFormat != format) {
                const auto borrowed = AcquireSerializedPayload(frame, format);
                MW_ASSERT(borrowed != nullptr, "Runtime tap serialization returned an empty payload.");
                payload = ibmw::transport::CopySerializedPayload(*borrowed);
                cachedFormat = format;
            }
            const auto sequence = ParseUint64(frame.context.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ));
            const auto publishTimestamp =
                ParseUint64(frame.context.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP));
            Enqueue(ibmw::transport::SerializedMessage{
                .topic = advertisement.topic,
                .identity = {.source_id = runtimeId, .publisher_id = publisherId, .sequence = sequence},
                .publish_timestamp = publishTimestamp,
                .receive_timestamp = ibmw::common::util::GetCurTimestampNs(),
                .source_driver = "runtime-tap",
                .payload = payload});
        } catch (const std::exception& error) {
            Fail("Runtime tap '" + id + "' failed to capture topic '" + std::string(frame.topic) +
                 "': " + error.what());
        } catch (...) {
            Fail("Runtime tap '" + id + "' failed to capture topic '" + std::string(frame.topic) + "'.");
        }
    }

    void Enqueue(ibmw::transport::SerializedMessage message)
    {
        const size_t bytes = message.PayloadSize();
        std::lock_guard lock(mutex);
        if (!accepting.load()) {
            return;
        }
        if (queue.size() >= MAX_QUEUED_MESSAGES ||
            (!queue.empty() && bytes > MAX_QUEUED_BYTES - std::min(queuedBytes, MAX_QUEUED_BYTES))) {
            ++droppedTotal;
            cv.notify_one();
            return;
        }
        queue.emplace_back(std::move(message));
        queuedBytes += bytes;
        cv.notify_one();
    }

    std::string Stop()
    {
        std::lock_guard stopLock(stopMutex);
        accepting = false;
        stopping = true;
        cv.notify_all();
        const int listenFd = serverFd.exchange(-1);
        if (listenFd >= 0) {
            ::shutdown(listenFd, SHUT_RDWR);
            ::close(listenFd);
        }
        const int connectedFd = clientFd.load();
        if (connectedFd >= 0) {
            ::shutdown(connectedFd, SHUT_RDWR);
        }
        if (streamThread.joinable()) {
            streamThread.join();
        }
        std::filesystem::remove(socketPath);
        std::lock_guard lock(mutex);
        return streamError;
    }

    ~Session() { static_cast<void>(Stop()); }
};

RuntimeTapServer::RuntimeTapServer(PublishTapCapability& publishTap, std::string runtimeId,
                                   std::filesystem::path socketDirectory, ibmw::common::util::LoggerWrapper logger)
    : publish_tap_(publishTap),
      runtime_id_(std::move(runtimeId)),
      socket_directory_(ibmw::extension::RuntimeRegistryDirectory(socketDirectory)),
      logger_(std::move(logger))
{}

RuntimeTapServer::~RuntimeTapServer()
{
    Shutdown();
}

void RuntimeTapServer::Start()
{
    bool expected = false;
    MW_ASSERT(started_.compare_exchange_strong(expected, true), "Runtime tap server is already started.");
    // Only for the side effect: create both directories and check that each is
    // private to this UID (the second call checks the parent only as an
    // ancestor). The descriptors are closed right away.
    runtime_graph::OpenRuntimeDirectory(socket_directory_.parent_path(), true);
    runtime_graph::OpenRuntimeDirectory(socket_directory_, true);
}

TapSessionDescriptor RuntimeTapServer::StartSession(const TopicAdvertisement& advertisement)
{
    MW_ASSERT(started_.load(), "Runtime tap server is not started.");
    MW_ASSERT(advertisement.runtime_id == runtime_id_, "Tap request runtime '{}' does not match '{}'.",
              advertisement.runtime_id, runtime_id_);
    uint64_t numericId = 0;
    {
        std::lock_guard lock(sessions_mutex_);
        numericId = next_session_id_++;
    }
    const std::string id = runtime_id_ + "-tap-" + std::to_string(numericId);
    auto session = std::make_shared<Session>();
    session->id = id;
    session->socketPath =
        socket_directory_ / ("tap-" + std::to_string(::getpid()) + "-" + std::to_string(numericId) + ".sock");
    session->advertisement = advertisement;
    session->Start();
    {
        std::lock_guard lock(sessions_mutex_);
        sessions_.emplace(id, session);
        sessions_by_publisher_.emplace(advertisement.publisher_id, session);
        const auto [word, mask] = TopicFilterBit(advertisement.topic.topic, kTopicFilterWords);
        topic_filter_[word].fetch_or(mask, std::memory_order_relaxed);
        if (publish_tap_handle_ == 0) {
            publish_tap_handle_ =
                publish_tap_.Register([this](ibmw::extension::MessageView& frame) { OnPublish(frame); });
            MW_ASSERT(publish_tap_handle_ != 0, "Failed to register publish tap.");
        }
    }
    return {.session_id = id, .stream_socket = session->socketPath.string()};
}

bool RuntimeTapServer::StopSession(std::string_view sessionId)
{
    std::shared_ptr<Session> session;
    uint64_t tapHandle = 0;
    {
        std::lock_guard lock(sessions_mutex_);
        const auto found = sessions_.find(std::string(sessionId));
        if (found == sessions_.end()) {
            return false;
        }
        session = std::move(found->second);
        sessions_.erase(found);
        const auto [first, last] = sessions_by_publisher_.equal_range(session->advertisement.publisher_id);
        for (auto item = first; item != last; ++item) {
            if (item->second == session) {
                sessions_by_publisher_.erase(item);
                break;
            }
        }
        RebuildTopicFilterLocked();
        if (sessions_.empty()) {
            tapHandle = publish_tap_handle_;
            publish_tap_handle_ = 0;
        }
    }
    if (tapHandle != 0) {
        publish_tap_.Unregister(tapHandle);
    }
    const std::string streamError = session->Stop();
    MW_ASSERT(streamError.empty(), "Runtime tap session '{}' failed: {}.", sessionId, streamError);
    return true;
}

void RuntimeTapServer::Shutdown()
{
    if (!started_.exchange(false)) {
        return;
    }
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions;
    uint64_t tapHandle = 0;
    {
        std::lock_guard lock(sessions_mutex_);
        sessions.swap(sessions_);
        sessions_by_publisher_.clear();
        RebuildTopicFilterLocked();
        tapHandle = publish_tap_handle_;
        publish_tap_handle_ = 0;
    }
    if (tapHandle != 0) {
        publish_tap_.Unregister(tapHandle);
    }
    for (auto& [id, session] : sessions) {
        const std::string streamError = session->Stop();
        if (!streamError.empty()) {
            MW_LOG(logger_, ibmw::common::util::kLogLevelError, "Runtime tap session '{}' stopped with an error: {}",
                   id, streamError);
        }
    }
}

void RuntimeTapServer::RebuildTopicFilterLocked()
{
    std::array<uint64_t, kTopicFilterWords> words{};
    for (const auto& [id, session] : sessions_) {
        const auto [word, mask] = TopicFilterBit(session->advertisement.topic.topic, kTopicFilterWords);
        words[word] |= mask;
    }
    for (size_t i = 0; i < kTopicFilterWords; ++i) {
        topic_filter_[i].store(words[i], std::memory_order_relaxed);
    }
}

void RuntimeTapServer::OnPublish(ibmw::extension::MessageView& frame)
{
    const auto [word, mask] = TopicFilterBit(frame.topic, kTopicFilterWords);
    if ((topic_filter_[word].load(std::memory_order_relaxed) & mask) == 0) {
        return;
    }
    CapturePublish(frame);
}

void RuntimeTapServer::CapturePublish(ibmw::extension::MessageView& frame)
{
    const std::string publisherId = std::string(frame.module_name) + "-" + std::to_string(frame.endpoint_index);
    std::vector<std::shared_ptr<Session>> matching;
    {
        std::lock_guard lock(sessions_mutex_);
        const auto [first, last] = sessions_by_publisher_.equal_range(publisherId);
        for (auto item = first; item != last; ++item) {
            const auto& session = item->second;
            // equal_range already matched publisher_id.
            if (session->advertisement.topic.topic == frame.topic &&
                session->advertisement.topic.msg_type == frame.msg_type) {
                matching.emplace_back(session);
            }
        }
    }
    if (matching.empty()) {
        return;
    }

    // Copy each format before returning to the publisher, then share the owned
    // immutable bytes across recorders. Borrowed views cannot outlive this call.
    std::sort(matching.begin(), matching.end(), [](const auto& lhs, const auto& rhs) {
        return lhs->advertisement.topic.serialization_type < rhs->advertisement.topic.serialization_type;
    });
    std::string_view cachedFormat;
    std::shared_ptr<ibmw::util::BufferArrayView> payload;
    for (const auto& session : matching) {
        session->Capture(frame, runtime_id_, publisherId, cachedFormat, payload);
    }
}

UnixRuntimeTapClient::UnixRuntimeTapClient(std::string controlSocket, DroppedMessageCallback droppedMessageCallback,
                                           StreamErrorCallback streamErrorCallback,
                                           ibmw::common::util::LoggerWrapper logger)
    : control_socket_(controlSocket),
      agent_client_(std::move(controlSocket)),
      dropped_message_callback_(std::move(droppedMessageCallback)),
      stream_error_callback_(std::move(streamErrorCallback)),
      logger_(std::move(logger))
{}

UnixRuntimeTapClient::~UnixRuntimeTapClient()
{
    try {
        StopTap();
    } catch (...) {
        // A destructor must not throw; stopping is best effort.
    }
}

void UnixRuntimeTapClient::StartTap(const TopicAdvertisement& advertisement,
                                    ibmw::transport::SerializedMessageCallback callback)
{
    bool expected = false;
    MW_ASSERT(running_.compare_exchange_strong(expected, true), "Runtime tap client is already running.");
    try {
        reported_dropped_total_ = 0;
        stop_requested_ = false;
        terminal_received_ = false;
        remote_closed_ = false;
        {
            std::lock_guard lock(stream_error_mutex_);
            stream_error_.reset();
        }
        const auto session = agent_client_.StartTap(advertisement.topic.topic, advertisement.publisher_id);
        session_id_ = session.session_id;
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        MW_ASSERT(fd >= 0, "Failed to create Runtime tap client socket.");
        stream_fd_ = fd;
        const auto address = MakeSocketAddress(session.stream_socket);
        MW_ASSERT(::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
                  "Failed to connect Runtime tap stream '{}': {}.", session.stream_socket, std::strerror(errno));
        RequireSameUid(fd);
        ConfigureRuntimeSocket(fd);
        reader_thread_ = std::thread([this, advertisement, callback = std::move(callback)]() mutable {
            ReadLoop(advertisement, std::move(callback));
        });
    } catch (...) {
        running_ = false;
        const int fd = stream_fd_.exchange(-1);
        if (fd >= 0) {
            ::close(fd);
        }
        if (!session_id_.empty()) {
            try {
                agent_client_.StopTap(session_id_);
            } catch (...) {
                // The agent may already be gone; the local side is closed anyway.
            }
            session_id_.clear();
        }
        throw;
    }
}

void UnixRuntimeTapClient::StopTap()
{
    if (!running_.exchange(false)) {
        return;
    }
    stop_requested_ = true;
    if (!session_id_.empty() && !remote_closed_.load()) {
        try {
            MW_ASSERT(agent_client_.StopTap(session_id_), "Runtime Agent did not recognize tap session '{}'.",
                      session_id_);
        } catch (const std::exception& error) {
            if (std::filesystem::exists(control_socket_)) {
                ReportStreamError("Runtime tap stop request failed: " + std::string(error.what()));
            } else {
                remote_closed_ = true;
            }
            const int fd = stream_fd_.load();
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR);
            }
        } catch (...) {
            if (std::filesystem::exists(control_socket_)) {
                ReportStreamError("Runtime tap stop request failed unexpectedly.");
            } else {
                remote_closed_ = true;
            }
            const int fd = stream_fd_.load();
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR);
            }
        }
    }
    if (reader_thread_.joinable()) {
        reader_thread_.join();
    }
    const int closedFd = stream_fd_.exchange(-1);
    if (closedFd >= 0) {
        ::close(closedFd);
    }
    session_id_.clear();
    std::optional<std::string> streamError;
    {
        std::lock_guard lock(stream_error_mutex_);
        streamError = stream_error_;
    }
    MW_ASSERT(!streamError, "{}", streamError.value_or(""));
}

namespace {
// Checks the fixed frame header; returns the JSON and payload sizes.
std::pair<uint32_t, uint64_t> ValidateWireHeader(const TapWireHeader& wire)
{
    const uint32_t magic = ntohl(wire.magic);
    const uint32_t protocolVersion = ntohl(wire.protocol_version);
    const uint32_t jsonSize = ntohl(wire.json_size);
    const uint64_t payloadSize = NetworkToHost64(wire.payload_size);
    MW_ASSERT(magic == kRuntimeTapMagic, "Invalid Runtime tap stream magic.");
    MW_ASSERT(protocolVersion == kRuntimeProtocolVersion, "Unsupported Runtime tap stream protocol version {}.",
              protocolVersion);
    MW_ASSERT(wire.reserved == 0, "Runtime tap stream reserved field is nonzero.");
    MW_ASSERT(jsonSize <= kRuntimeMaxStreamHeader, "Runtime tap header is too large.");
    MW_ASSERT(payloadSize <= kRuntimeMaxStreamPayload, "Runtime tap payload is too large.");
    return {jsonSize, payloadSize};
}
} // namespace

template <class Result>
void UnixRuntimeTapClient::HandleHeaderFailure(const Result& result, const std::string& topic)
{
    if (result.status == ReceiveStatus::END_OF_STREAM) {
        if (!stop_requested_.load() && !terminal_received_.load()) {
            remote_closed_ = true;
            MW_LOG(logger_, ibmw::common::util::kLogLevelWarn,
                   "Runtime tap stream for '{}' closed at a frame boundary; "
                   "waiting for discovery to remove or replace the endpoint.",
                   topic);
        }
        return;
    }
    if (stop_requested_.load()) {
        return;
    }
    if (result.status == ReceiveStatus::TRUNCATED) {
        ReportStreamError("Runtime tap stream for '" + topic + "' ended with a partial frame header.");
    } else {
        ReportStreamError("Runtime tap stream receive failed for '" + topic +
                          "': " + std::system_category().message(result.errorNumber));
    }
}

template <class Result>
void UnixRuntimeTapClient::ReportBodyFailure(const Result& failure, const std::string& topic)
{
    if (failure.status == ReceiveStatus::RECEIVE_ERROR) {
        ReportStreamError("Runtime tap stream body receive failed for '" + topic +
                          "': " + std::system_category().message(failure.errorNumber));
    } else {
        ReportStreamError("Runtime tap stream for '" + topic + "' ended with a partial frame body.");
    }
}

bool UnixRuntimeTapClient::DispatchFrame(const std::string& jsonData, std::vector<uint8_t>& payload,
                                         const TopicAdvertisement& advertisement,
                                         ibmw::transport::SerializedMessageCallback& callback)
{
    const auto metadata = nlohmann::json::parse(jsonData);
    const std::string kind = metadata.value("kind", "message");
    const uint64_t droppedTotal = metadata.value("dropped_total", 0ull);
    ReportDroppedTotal(droppedTotal);
    if (kind == "dropped") {
        MW_ASSERT(payload.empty(), "Runtime tap drop frame contains a payload.");
        return true;
    }
    if (kind == "terminal") {
        MW_ASSERT(payload.empty(), "Runtime tap terminal frame contains a payload.");
        terminal_received_ = true;
        const bool ok = metadata.value("ok", false);
        const std::string terminalError = metadata.value("error", "");
        if (!ok) {
            ReportStreamError(terminalError.empty() ? "Runtime tap stream reported an unspecified failure."
                                                    : terminalError);
        } else if (!stop_requested_.load()) {
            remote_closed_ = true;
        }
        return false;
    }
    MW_ASSERT(kind == "message", "Unknown Runtime tap frame kind '{}'.", kind);
    callback(
        ibmw::transport::SerializedMessage{.topic = advertisement.topic,
                                           .identity = {.source_id = metadata.at("source_id").get<std::string>(),
                                                        .publisher_id = metadata.at("publisher_id").get<std::string>(),
                                                        .sequence = metadata.at("sequence").get<uint64_t>()},
                                           .publish_timestamp = metadata.at("publish_timestamp").get<uint64_t>(),
                                           .receive_timestamp = metadata.at("receive_timestamp").get<uint64_t>(),
                                           .source_driver = metadata.at("source_driver").get<std::string>(),
                                           .payload = MakeOwnedPayload(std::move(payload))});
    return true;
}

bool UnixRuntimeTapClient::ReadFrame(int fd, const TopicAdvertisement& advertisement,
                                     ibmw::transport::SerializedMessageCallback& callback)
{
    TapWireHeader wire{};
    const auto headerResult = ReceiveAll(fd, &wire, sizeof(wire));
    if (headerResult.status != ReceiveStatus::RECEIVE_OK) {
        HandleHeaderFailure(headerResult, advertisement.topic.topic);
        return false;
    }
    const auto [jsonSize, payloadSize] = ValidateWireHeader(wire);

    std::string jsonData(jsonSize, '\0');
    std::vector<uint8_t> payload;
    const auto jsonResult = ReceiveAll(fd, jsonData.data(), jsonData.size());
    const auto payloadResult = jsonResult.status == ReceiveStatus::RECEIVE_OK
                                   ? ReceivePayload(fd, payload, static_cast<size_t>(payloadSize))
                                   : ReceiveResult{.status = ReceiveStatus::TRUNCATED};
    if (jsonResult.status != ReceiveStatus::RECEIVE_OK || payloadResult.status != ReceiveStatus::RECEIVE_OK) {
        if (!stop_requested_.load()) {
            ReportBodyFailure(jsonResult.status != ReceiveStatus::RECEIVE_OK ? jsonResult : payloadResult,
                              advertisement.topic.topic);
        }
        return false;
    }
    return DispatchFrame(jsonData, payload, advertisement, callback);
}

void UnixRuntimeTapClient::ReadLoop(TopicAdvertisement advertisement,
                                    ibmw::transport::SerializedMessageCallback callback)
{
    try {
        const int fd = stream_fd_.load();
        while (ReadFrame(fd, advertisement, callback)) {
        }
    } catch (const std::exception& error) {
        ReportStreamError("Runtime tap stream failed for '" + advertisement.topic.topic + "': " + error.what());
    } catch (...) {
        ReportStreamError("Runtime tap stream failed for '" + advertisement.topic.topic + "' with an unknown error.");
    }
}

void UnixRuntimeTapClient::ReportDroppedTotal(uint64_t droppedTotal)
{
    MW_ASSERT(droppedTotal >= reported_dropped_total_, "Runtime tap dropped-message counter regressed from {} to {}.",
              reported_dropped_total_, droppedTotal);
    const uint64_t delta = droppedTotal - reported_dropped_total_;
    reported_dropped_total_ = droppedTotal;
    if (delta == 0) {
        return;
    }
    if (dropped_message_callback_) {
        dropped_message_callback_(delta);
    } else {
        MW_LOG(logger_, ibmw::common::util::kLogLevelWarn,
               "Runtime tap reported {} dropped message(s), but no accounting callback is installed.", delta);
    }
}

void UnixRuntimeTapClient::ReportStreamError(std::string error)
{
    bool firstError = false;
    {
        std::lock_guard lock(stream_error_mutex_);
        if (!stream_error_) {
            stream_error_ = error;
            firstError = true;
        }
    }
    if (!firstError) {
        return;
    }
    const int fd = stream_fd_.load();
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
    }
    MW_LOG(logger_, ibmw::common::util::kLogLevelError, "{}", error);
    if (stream_error_callback_) {
        try {
            stream_error_callback_(error);
        } catch (const std::exception& callbackError) {
            MW_LOG(logger_, ibmw::common::util::kLogLevelError, "Runtime tap stream-error callback failed: {}",
                   callbackError.what());
        } catch (...) {
            MW_LOG(logger_, ibmw::common::util::kLogLevelError,
                   "Runtime tap stream-error callback failed unexpectedly.");
        }
    }
}

} // namespace ibmw::runtime::core::topic_io
