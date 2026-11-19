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

#include "record_playback_ext/player/player.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <exception>
#include <set>
#include <thread>
#include <unordered_map>

#include <unistd.h>

#include "base/exception.h"
#include "base/time_util.h"
#include "engine/runtime_graph/runtime_registry.h"
#include "engine/runtime_graph/topic_graph.h"
#include "record_playback_ext/runtime/runtime_playback_stream.h"

namespace ibmw::extensions::record_playback_extension {

using ibmw::runtime::core::runtime_graph::RuntimeRegistry;
using ibmw::runtime::core::runtime_graph::TopicAdvertisement;
using ibmw::runtime::core::runtime_graph::TopicGraph;

namespace {

using SteadyClock = std::chrono::steady_clock;
constexpr std::chrono::milliseconds STOP_POLL_INTERVAL(20);
constexpr std::chrono::milliseconds ROUTE_RETRY_INTERVAL(100);
constexpr std::chrono::milliseconds PAUSE_POLL_INTERVAL(50);

std::string TopicKey(std::string_view topic, std::string_view msgType, std::string_view serializationType)
{
    return std::string(topic) + '\0' + std::string(msgType) + '\0' + std::string(serializationType);
}

std::string PlaybackSessionId(uint64_t loopIndex)
{
    return "playback-" + std::to_string(::getpid()) + "-" + std::to_string(ibmw::common::util::GetCurTimestampNs()) +
           "-" + std::to_string(loopIndex);
}

bool IsLocalOnly(const TopicAdvertisement& advertisement)
{
    return advertisement.topic.available_drivers.empty() ||
           std::all_of(advertisement.topic.available_drivers.begin(), advertisement.topic.available_drivers.end(),
                       [](std::string_view driver) { return driver == "local"; });
}

struct Route {
    TopicAdvertisement advertisement;
    std::unique_ptr<UnixRuntimePlaybackClient> client;
    bool player_owned = false;
};

using RouteMap = std::unordered_map<std::string, std::vector<Route>>;

void StopRoutes(RouteMap& routes)
{
    std::exception_ptr error;
    for (auto& [key, entries] : routes) {
        static_cast<void>(key);
        for (auto& entry : entries) {
            if (entry.client) {
                try {
                    entry.client->Stop();
                } catch (...) {
                    if (!error) {
                        error = std::current_exception();
                    }
                }
            }
        }
    }
    routes.clear();
    if (error) {
        std::rethrow_exception(error);
    }
}

std::vector<TopicAdvertisement> SelectAdvertisements(const std::vector<TopicAdvertisement>& advertisements,
                                                     const BagChannelInfo& channel, std::string_view runtimeId,
                                                     const BagPlayer::RouteCompatibilityCallback& compatibilityCallback)
{
    std::vector<TopicAdvertisement> matching;
    for (const auto& advertisement : advertisements) {
        if (advertisement.runtime_id != runtimeId || advertisement.published ||
            advertisement.topic.msg_type != channel.topic.msg_type) {
            continue;
        }
        const bool exact = advertisement.topic.serialization_type == channel.topic.serialization_type &&
                           advertisement.topic.schema.schema_hash == channel.topic.schema.schema_hash;
        if (!exact && (!compatibilityCallback || !compatibilityCallback(channel, advertisement))) {
            continue;
        }
        matching.emplace_back(advertisement);
    }
    if (matching.empty()) {
        return {};
    }

    std::vector<TopicAdvertisement> result;
    std::set<std::string> runtimes;
    for (const auto& advertisement : matching) {
        if (IsLocalOnly(advertisement) && runtimes.emplace(advertisement.runtime_id).second) {
            result.emplace_back(advertisement);
        }
    }
    return result;
}

bool InterruptibleDelay(PlayerControl& control, double seconds)
{
    if (seconds <= 0.0) {
        return !control.IsStopped();
    }
    const auto deadline =
        SteadyClock::now() + std::chrono::duration_cast<SteadyClock::duration>(std::chrono::duration<double>(seconds));
    while (!control.IsStopped() && SteadyClock::now() < deadline) {
        std::this_thread::sleep_for(STOP_POLL_INTERVAL);
    }
    return !control.IsStopped();
}

} // namespace

void PlayerControl::TogglePause()
{
    {
        std::lock_guard lock(mutex_);
        paused_ = !paused_;
    }
    cv_.notify_all();
}

void PlayerControl::Stop()
{
    stopped_ = true;
    cv_.notify_all();
}

bool PlayerControl::IsPaused() const
{
    std::lock_guard lock(mutex_);
    return paused_;
}

BagPlayer::BagPlayer(const BagReader& reader, PlayerOptions options, PlayerControl& control,
                     EventCallback eventCallback, PlayerPublisherSupportCallback playerPublisherSupportCallback,
                     PlayerPublishCallback playerPublishCallback, RouteCompatibilityCallback routeCompatibilityCallback,
                     TranscodeCallback transcodeCallback)
    : reader_(reader),
      options_(std::move(options)),
      control_(control),
      event_callback_(std::move(eventCallback)),
      player_publisher_support_callback_(std::move(playerPublisherSupportCallback)),
      player_publish_callback_(std::move(playerPublishCallback)),
      route_compatibility_callback_(std::move(routeCompatibilityCallback)),
      transcode_callback_(std::move(transcodeCallback))
{
    MW_ASSERT(options_.read_ahead_queue_size > 0, "Read-ahead queue cannot be zero.");
    MW_ASSERT(options_.rate > 0.0, "Playback rate must be greater than zero.");
    MW_ASSERT(options_.delay_seconds >= 0.0, "Playback delay cannot be negative.");
    MW_ASSERT(options_.start_offset_seconds >= 0.0, "Playback start offset cannot be negative.");
}

uint64_t BagPlayer::Play()
{
    uint64_t published = 0;
    uint64_t loopIndex = 0;
    do {
        if (!InterruptibleDelay(control_, options_.delay_seconds)) {
            break;
        }
        published += PlayOnce(loopIndex++);
    } while (options_.loop && !control_.IsStopped());
    return published;
}

uint64_t BagPlayer::PlayOnce(uint64_t loopIndex)
{
    const auto& info = reader_.Info();
    const std::set<std::string> selectedTopics(options_.topics.begin(), options_.topics.end());
    std::unordered_map<std::string, BagChannelInfo> routeChannels;
    for (auto channel : info.channels) {
        if (!selectedTopics.empty() && !selectedTopics.contains(channel.topic.topic)) {
            continue;
        }
        const auto remap = options_.remaps.find(channel.topic.topic);
        if (remap != options_.remaps.end()) {
            channel.topic.topic = remap->second;
        }
        routeChannels.try_emplace(
            TopicKey(channel.topic.topic, channel.topic.msg_type, channel.topic.serialization_type),
            std::move(channel));
    }
    MW_ASSERT(!routeChannels.empty(), "No bag topics match the playback selection.");

    RouteMap routes;
    RuntimeRegistry registry(options_.runtime_registry_path);
    bool waitingPrinted = false;
    while (!control_.IsStopped()) {
        TopicGraph graph;
        if (!options_.runtime_routes.empty()) {
            graph.ReplaceRuntimes(registry.DiscoverLocalRuntimes());
        }
        bool complete = true;
        RouteMap candidateRoutes;
        const auto addRoutes = [&candidateRoutes](const std::string& key,
                                                  std::vector<TopicAdvertisement> advertisements) {
            auto& entries = candidateRoutes[key];
            for (auto advertisement : advertisements) {
                auto client = std::make_unique<UnixRuntimePlaybackClient>(advertisement.control_socket);
                try {
                    client->Start(advertisement);
                } catch (...) {
                    return false;
                }
                entries.emplace_back(Route{
                    .advertisement = std::move(advertisement), .client = std::move(client), .player_owned = false});
            }
            return true;
        };
        for (const auto& [key, channel] : routeChannels) {
            bool playerOwned = false;
            if (player_publisher_support_callback_) {
                TopicAdvertisement publisher{.runtime_id = "bag-player",
                                             .publisher_id = "player-owned",
                                             .topic = channel.topic,
                                             .published = false};
                if (player_publisher_support_callback_(publisher)) {
                    candidateRoutes[key].emplace_back(
                        Route{.advertisement = std::move(publisher), .player_owned = true});
                    playerOwned = true;
                }
            }
            const auto runtimeRoute = options_.runtime_routes.find(key);
            if (runtimeRoute != options_.runtime_routes.end()) {
                auto advertisements = SelectAdvertisements(graph.Find(channel.topic.topic), channel,
                                                           runtimeRoute->second, route_compatibility_callback_);
                if (advertisements.empty() || !addRoutes(key, std::move(advertisements))) {
                    complete = false;
                    break;
                }
            }
            MW_ASSERT(playerOwned || runtimeRoute != options_.runtime_routes.end(),
                      "No configured playback route for topic '{}'.", channel.topic.topic);
        }
        if (complete) {
            routes = std::move(candidateRoutes);
            break;
        }
        StopRoutes(candidateRoutes);
        if (!waitingPrinted && event_callback_) {
            event_callback_("Waiting for configured subscriber Runtime(s)...");
            waitingPrinted = true;
        }
        std::this_thread::sleep_for(ROUTE_RETRY_INTERVAL);
    }
    if (control_.IsStopped()) {
        StopRoutes(routes);
        return 0;
    }
    if (event_callback_) {
        for (const auto& [key, entries] : routes) {
            static_cast<void>(key);
            for (const auto& entry : entries) {
                if (entry.player_owned) {
                    event_callback_("  " + entry.advertisement.topic.topic + " -> Player-owned publisher");
                } else {
                    event_callback_("  " + entry.advertisement.topic.topic + " -> Runtime " +
                                    entry.advertisement.runtime_id + " embedded publisher");
                }
            }
        }
    }

    struct QueueState {
        std::mutex mutex;
        std::condition_variable can_push;
        std::condition_variable can_pop;
        std::deque<BagMessage> messages;
        bool finished = false;
        bool stopped = false;
        std::exception_ptr error;
    } queue;

    const uint64_t offsetNs = static_cast<uint64_t>(options_.start_offset_seconds * 1000000000.0);
    const uint64_t playbackStartTimestamp = info.start_timestamp + offsetNs;
    BagReadOptions readOptions{.start_timestamp = playbackStartTimestamp, .topics = options_.topics};
    std::thread producer([this, &readOptions, &queue] {
        try {
            reader_.ReadMessages(readOptions, [this, &queue](BagMessage&& message) {
                std::unique_lock lock(queue.mutex);
                queue.can_push.wait(lock, [this, &queue] {
                    return queue.stopped || control_.IsStopped() ||
                           queue.messages.size() < options_.read_ahead_queue_size;
                });
                if (queue.stopped || control_.IsStopped()) {
                    return false;
                }
                queue.messages.emplace_back(std::move(message));
                queue.can_pop.notify_one();
                return true;
            });
        } catch (...) {
            std::lock_guard lock(queue.mutex);
            queue.error = std::current_exception();
        }
        {
            std::lock_guard lock(queue.mutex);
            queue.finished = true;
        }
        queue.can_pop.notify_all();
    });

    const std::string sessionId = PlaybackSessionId(loopIndex);
    auto wallOrigin = SteadyClock::now();
    auto pauseStarted = SteadyClock::time_point{};
    uint64_t published = 0;
    std::exception_ptr playbackError;
    const auto publishToRoute = [this](const std::vector<Route>& route,
                                       const ibmw::transport::SerializedMessage& output) {
        for (size_t index = 0; index < route.size(); ++index) {
            auto copy = output;
            if (index + 1 != route.size()) {
                copy.payload = ibmw::transport::CopySerializedPayload(*output.payload);
            }
            const auto& target = route[index].advertisement;
            const bool exact = copy.topic.serialization_type == target.topic.serialization_type &&
                               copy.topic.schema.schema_hash == target.topic.schema.schema_hash;
            if (!exact) {
                MW_ASSERT(transcode_callback_, "No playback transcoder for topic '{}'.", target.topic.topic);
                copy = transcode_callback_(target, copy);
            } else {
                copy.topic = target.topic;
            }
            if (route[index].player_owned) {
                MW_ASSERT(player_publish_callback_, "Player publisher callback is unavailable.");
                player_publish_callback_(target, copy);
            } else {
                route[index].client->Publish(copy);
            }
        }
    };
    try {
        while (!control_.IsStopped()) {
            BagMessage message;
            {
                std::unique_lock lock(queue.mutex);
                queue.can_pop.wait(
                    lock, [this, &queue] { return control_.IsStopped() || !queue.messages.empty() || queue.finished; });
                if (control_.IsStopped() || (queue.messages.empty() && queue.finished)) {
                    break;
                }
                message = std::move(queue.messages.front());
                queue.messages.pop_front();
                queue.can_push.notify_one();
            }

            const auto relativeNs =
                static_cast<uint64_t>(static_cast<double>(message.log_time - playbackStartTimestamp) / options_.rate);
            while (!control_.IsStopped()) {
                std::unique_lock controlLock(control_.mutex_);
                if (control_.paused_) {
                    if (pauseStarted == SteadyClock::time_point{}) {
                        pauseStarted = SteadyClock::now();
                    }
                    control_.cv_.wait_for(controlLock, PAUSE_POLL_INTERVAL);
                    continue;
                }
                if (pauseStarted != SteadyClock::time_point{}) {
                    wallOrigin += SteadyClock::now() - pauseStarted;
                    pauseStarted = {};
                }
                const auto messageTarget = wallOrigin + std::chrono::nanoseconds(relativeNs);
                if (SteadyClock::now() < messageTarget) {
                    control_.cv_.wait_until(controlLock, messageTarget);
                    continue;
                }
                break;
            }
            if (control_.IsStopped()) {
                break;
            }

            const auto remap = options_.remaps.find(message.channel.topic.topic);
            if (remap != options_.remaps.end()) {
                message.channel.topic.topic = remap->second;
            }
            const auto route = routes.find(TopicKey(message.channel.topic.topic, message.channel.topic.msg_type,
                                                    message.channel.topic.serialization_type));
            MW_ASSERT(route != routes.end(), "No playback route for topic '{}'.", message.channel.topic.topic);
            ibmw::transport::SerializedMessage output{
                .topic = message.channel.topic,
                .identity = {.source_id = sessionId,
                             .publisher_id = "channel-" + std::to_string(message.channel.id),
                             .sequence = message.sequence},
                .publish_timestamp = message.publish_time,
                .receive_timestamp = message.log_time,
                .source_driver = "runtime-playback",
                .payload = std::move(message.payload)};
            publishToRoute(route->second, output);
            ++published;
        }
    } catch (...) {
        playbackError = std::current_exception();
    }

    {
        std::lock_guard lock(queue.mutex);
        queue.stopped = true;
    }
    queue.can_push.notify_all();
    queue.can_pop.notify_all();
    if (producer.joinable()) {
        producer.join();
    }
    std::exception_ptr routeStopError;
    try {
        StopRoutes(routes);
    } catch (...) {
        routeStopError = std::current_exception();
    }
    if (playbackError) {
        std::rethrow_exception(playbackError);
    }
    if (queue.error) {
        std::rethrow_exception(queue.error);
    }
    if (routeStopError) {
        std::rethrow_exception(routeStopError);
    }
    return published;
}

} // namespace ibmw::extensions::record_playback_extension
