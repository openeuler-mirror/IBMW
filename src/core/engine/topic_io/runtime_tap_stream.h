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

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "base/log_util.h"
#include "engine/topic_io/runtime_tap_source.h"
#include "engine/runtime_graph/runtime_graph_client.h"
#include "extension_api/ibmw_extension_runtime.h"

namespace ibmw::runtime::core::topic_io {

using ibmw::runtime::core::runtime_graph::RuntimeGraphAgentClient;
using ibmw::runtime::core::runtime_graph::TapSessionDescriptor;
using ibmw::runtime::core::runtime_graph::TopicAdvertisement;

// The host supplies message views; the stream owns queued serialized payloads.
class PublishTapCapability {
public:
    using Callback = std::function<void(ibmw::extension::MessageView&)>;
    virtual ~PublishTapCapability() = default;
    virtual uint64_t Register(Callback callback) = 0;
    virtual bool Unregister(uint64_t handle) = 0;
};

class RuntimeTapServer {
public:
    RuntimeTapServer(PublishTapCapability& publishTap, std::string runtimeId, std::filesystem::path socketDirectory,
                     ibmw::common::util::LoggerWrapper logger = {});
    ~RuntimeTapServer();

    RuntimeTapServer(const RuntimeTapServer&) = delete;
    RuntimeTapServer& operator=(const RuntimeTapServer&) = delete;

    void Start();
    TapSessionDescriptor StartSession(const TopicAdvertisement& advertisement);
    bool StopSession(std::string_view sessionId);
    void Shutdown();

private:
    struct Session;

    void OnPublish(ibmw::extension::MessageView& frame);
    // Out of line so the filtered-out OnPublish stays a short tail call.
    [[gnu::noinline]] void CapturePublish(ibmw::extension::MessageView& frame);
    void RebuildTopicFilterLocked();

    static constexpr size_t kTopicFilterWords = 4;

    PublishTapCapability& publish_tap_;
    const std::string runtime_id_;
    const std::filesystem::path socket_directory_;
    ibmw::common::util::LoggerWrapper logger_;
    std::atomic<bool> started_{false};
    uint64_t publish_tap_handle_ = 0;
    std::mutex sessions_mutex_;
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions_;
    std::unordered_multimap<std::string, std::shared_ptr<Session>> sessions_by_publisher_;
    uint64_t next_session_id_ = 1;
    // One bit per hashed topic of an open session, written under
    // sessions_mutex_. A publish whose bit is clear has no session, so
    // OnPublish returns without the lock or an allocation.
    std::array<std::atomic<uint64_t>, kTopicFilterWords> topic_filter_{};
};

class UnixRuntimeTapClient final : public RuntimeTapClient {
public:
    using DroppedMessageCallback = std::function<void(uint64_t)>;
    using StreamErrorCallback = std::function<void(const std::string&)>;

    explicit UnixRuntimeTapClient(std::string controlSocket, DroppedMessageCallback droppedMessageCallback = {},
                                  StreamErrorCallback streamErrorCallback = {},
                                  ibmw::common::util::LoggerWrapper logger = {});
    ~UnixRuntimeTapClient() override;

    void StartTap(const TopicAdvertisement& advertisement,
                  ibmw::transport::SerializedMessageCallback callback) override;
    void StopTap() override;

private:
    void ReadLoop(TopicAdvertisement advertisement, ibmw::transport::SerializedMessageCallback callback);
    bool ReadFrame(int fd, const TopicAdvertisement& advertisement,
                   ibmw::transport::SerializedMessageCallback& callback);
    bool DispatchFrame(const std::string& jsonData, std::vector<uint8_t>& payload,
                       const TopicAdvertisement& advertisement, ibmw::transport::SerializedMessageCallback& callback);
    template <class Result>
    void HandleHeaderFailure(const Result& result, const std::string& topic);
    template <class Result>
    void ReportBodyFailure(const Result& failure, const std::string& topic);
    void ReportDroppedTotal(uint64_t droppedTotal);
    void ReportStreamError(std::string error);

    const std::string control_socket_;
    RuntimeGraphAgentClient agent_client_;
    DroppedMessageCallback dropped_message_callback_;
    StreamErrorCallback stream_error_callback_;
    ibmw::common::util::LoggerWrapper logger_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> terminal_received_{false};
    std::atomic<bool> remote_closed_{false};
    std::atomic<int> stream_fd_{-1};
    std::string session_id_;
    std::thread reader_thread_;
    uint64_t reported_dropped_total_ = 0;
    std::mutex stream_error_mutex_;
    std::optional<std::string> stream_error_;
};

} // namespace ibmw::runtime::core::topic_io
