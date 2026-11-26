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
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "engine/runtime_graph/topic_advertisement.h"
#include "record_playback_ext/storage/bag_reader.h"

namespace ibmw::extensions::record_playback_extension {

using ibmw::runtime::core::runtime_graph::TopicAdvertisement;

struct PlayerOptions {
    size_t read_ahead_queue_size = 1000;
    double rate = 1.0;
    std::vector<std::string> topics;
    bool loop = false;
    std::map<std::string, std::string> remaps;
    double delay_seconds = 0.0;
    bool start_paused = false;
    double start_offset_seconds = 0.0;
    std::map<std::string, std::string> runtime_routes;
    std::filesystem::path runtime_registry_path = ibmw::extension::DefaultRuntimeRegistryPath();
};

class PlayerControl {
public:
    explicit PlayerControl(bool startPaused) : paused_(startPaused) {}

    void TogglePause();
    void Stop();
    bool IsPaused() const;
    bool IsStopped() const noexcept { return stopped_.load(); }

private:
    friend class BagPlayer;

    std::atomic<bool> stopped_{false};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool paused_ = false;
};

class BagPlayer {
public:
    using EventCallback = std::function<void(std::string_view message)>;
    using PlayerPublisherSupportCallback = std::function<bool(const TopicAdvertisement& advertisement)>;
    using PlayerPublishCallback =
        std::function<void(const TopicAdvertisement& advertisement, const ibmw::transport::SerializedMessage& message)>;
    using RouteCompatibilityCallback =
        std::function<bool(const BagChannelInfo& channel, const TopicAdvertisement& advertisement)>;
    using TranscodeCallback = std::function<ibmw::transport::SerializedMessage(
        const TopicAdvertisement& advertisement, const ibmw::transport::SerializedMessage& message)>;

    BagPlayer(const BagReader& reader, PlayerOptions options, PlayerControl& control, EventCallback eventCallback = {},
              PlayerPublisherSupportCallback playerPublisherSupportCallback = {},
              PlayerPublishCallback playerPublishCallback = {},
              RouteCompatibilityCallback routeCompatibilityCallback = {}, TranscodeCallback transcodeCallback = {});

    uint64_t Play();

private:
    uint64_t PlayOnce(uint64_t loopIndex);
    // Paces playback, holding while paused; returns false once playback is stopped.
    bool WaitForMessageTime(uint64_t relativeNs, std::chrono::steady_clock::time_point& wallOrigin,
                            std::chrono::steady_clock::time_point& pauseStarted);

    const BagReader& reader_;
    PlayerOptions options_;
    PlayerControl& control_;
    EventCallback event_callback_;
    PlayerPublisherSupportCallback player_publisher_support_callback_;
    PlayerPublishCallback player_publish_callback_;
    RouteCompatibilityCallback route_compatibility_callback_;
    TranscodeCallback transcode_callback_;
};

} // namespace ibmw::extensions::record_playback_extension
