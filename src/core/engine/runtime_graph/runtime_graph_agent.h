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

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/log_util.h"
#include "engine/runtime_graph/runtime_registration.h"
#include "extension_api/ibmw_module_lifecycle.h"

namespace ibmw::runtime::core::runtime_graph {

using ibmw::extension::TapSessionDescriptor;

class RuntimeGraphAgent {
public:
    struct Options {
        RuntimeRegistration registration;
        std::filesystem::path registry_path = ibmw::extension::DefaultRuntimeRegistryPath();
        ibmw::common::util::LoggerWrapper logger = {};
    };

    using StartTapHandler = ibmw::extension::RuntimeGraphV1::StartTapHandler;
    using StopTapHandler = ibmw::extension::RuntimeGraphV1::StopTapHandler;
    using StartPlaybackHandler = ibmw::extension::RuntimeGraphV1::StartPlaybackHandler;
    using StopPlaybackHandler = ibmw::extension::RuntimeGraphV1::StopPlaybackHandler;
    using ListModuleLifecycleHandler = std::function<std::vector<ibmw::extension::ModuleLifecycleStatus>()>;

    explicit RuntimeGraphAgent(Options options);
    ~RuntimeGraphAgent();

    RuntimeGraphAgent(const RuntimeGraphAgent&) = delete;
    RuntimeGraphAgent& operator=(const RuntimeGraphAgent&) = delete;

    void SetStartTapHandler(StartTapHandler handler);
    void SetStopTapHandler(StopTapHandler handler);
    void SetStartPlaybackHandler(StartPlaybackHandler handler);
    void SetStopPlaybackHandler(StopPlaybackHandler handler);
    void SetListModuleLifecycleHandler(ListModuleLifecycleHandler handler);

    void Initialize();
    void Start();
    void Shutdown();

    const RuntimeRegistration& Registration() const noexcept { return options_.registration; }

    // Before Start only; initialized registrations retain their process identity.
    void UpdateRegistration(RuntimeRegistration registration);

private:
    enum class State {
        kCreated,
        kInitialized,
        kRunning,
        kStopped,
    };

    void Serve();
    void HandleClient(int clientFd);
    nlohmann::json HandleRequest(const nlohmann::json& request);
    bool HandleQueryMethod(const std::string& method, const nlohmann::json& params, nlohmann::json& result);
    bool HandleSessionMethod(const std::string& method, const nlohmann::json& params, nlohmann::json& result);
    void BindControlSocket(const std::string& controlSocket);
    TopicAdvertisement FindTopic(const nlohmann::json& params) const;
    void ReportDroppedClient(std::string_view reason);

    Options options_;
    std::filesystem::path registration_path_;
    std::atomic<State> state_ = State::kCreated;
    std::atomic<int> server_fd_ = -1;
    std::atomic<int> client_fd_ = -1;
    std::thread server_thread_;
    // Only touched by the serving thread.
    uint64_t dropped_clients_ = 0;
    std::chrono::steady_clock::time_point last_drop_log_{};
    StartTapHandler start_tap_handler_;
    StopTapHandler stop_tap_handler_;
    StartPlaybackHandler start_playback_handler_;
    StopPlaybackHandler stop_playback_handler_;
    ListModuleLifecycleHandler list_module_lifecycle_handler_;
};

} // namespace ibmw::runtime::core::runtime_graph
