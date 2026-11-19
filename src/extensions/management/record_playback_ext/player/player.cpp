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
using RouteChannelMap = std::unordered_map<std::string, BagChannelInfo>;

void StopRoute(Route& entry, std::exception_ptr& error)
{
    if (!entry.client) {
        return;
    }
    try {
        entry.client->Stop();
    } catch (...) {
        if (!error) {
            error = std::current_exception();
        }
    }
}

void StopRoutes(RouteMap& routes)
{
    std::exception_ptr error;
    for (auto& [key, entries] : routes) {
        static_cast<void>(key);
        for (auto& entry : entries) {
            StopRoute(entry, error);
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

RouteChannelMap SelectRouteChannels(const BagInfo& info, const PlayerOptions& options)
{
    const std::set<std::string> selectedTopics(options.topics.begin(), options.topics.end());
    RouteChannelMap routeChannels;
    for (auto channel : info.channels) {
        if (!selectedTopics.empty() && !selectedTopics.contains(channel.topic.topic)) {
            continue;
        }
        const auto remap = options.remaps.find(channel.topic.topic);
        if (remap != options.remaps.end()) {
            channel.topic.topic = remap->second;
        }
        routeChannels.try_emplace(
            TopicKey(channel.topic.topic, channel.topic.msg_type, channel.topic.serialization_type),
            std::move(channel));
    }
    MW_ASSERT(!routeChannels.empty(), "No bag topics match the playback selection.");
    return routeChannels;
}

// Callbacks and options used while connecting the playback routes.
struct RouteSetup {
    const PlayerOptions& options;
    const PlayerControl& control;
    const BagPlayer::EventCallback& event_callback;
    const BagPlayer::PlayerPublisherSupportCallback& publisher_support_callback;
    const BagPlayer::RouteCompatibilityCallback& compatibility_callback;
};

bool AddRuntimeRoutes(RouteMap& candidateRoutes, const std::string& key, std::vector<TopicAdvertisement> advertisements)
{
    auto& entries = candidateRoutes[key];
    for (auto advertisement : advertisements) {
        auto client = std::make_unique<UnixRuntimePlaybackClient>(advertisement.control_socket);
        try {
            client->Start(advertisement);
        } catch (...) {
            return false;
        }
        entries.emplace_back(
            Route{.advertisement = std::move(advertisement), .client = std::move(client), .player_owned = false});
    }
    return true;
}

bool AddPlayerOwnedRoute(RouteMap& candidateRoutes, const std::string& key, const BagChannelInfo& channel,
                         const BagPlayer::PlayerPublisherSupportCallback& supportCallback)
{
    if (!supportCallback) {
        return false;
    }
    TopicAdvertisement publisher{
        .runtime_id = "bag-player", .publisher_id = "player-owned", .topic = channel.topic, .published = false};
    if (!supportCallback(publisher)) {
        return false;
    }
    candidateRoutes[key].emplace_back(Route{.advertisement = std::move(publisher), .player_owned = true});
    return true;
}

// Returns false when a configured subscriber Runtime is not ready yet.
bool AddCandidateRoutes(const RouteSetup& setup, const RouteChannelMap& routeChannels, const TopicGraph& graph,
                        RouteMap& candidateRoutes)
{
    for (const auto& [key, channel] : routeChannels) {
        const bool playerOwned = AddPlayerOwnedRoute(candidateRoutes, key, channel, setup.publisher_support_callback);
        const auto runtimeRoute = setup.options.runtime_routes.find(key);
        if (runtimeRoute != setup.options.runtime_routes.end()) {
            auto advertisements = SelectAdvertisements(graph.Find(channel.topic.topic), channel, runtimeRoute->second,
                                                       setup.compatibility_callback);
            if (advertisements.empty() || !AddRuntimeRoutes(candidateRoutes, key, std::move(advertisements))) {
                return false;
            }
        }
        MW_ASSERT(playerOwned || runtimeRoute != setup.options.runtime_routes.end(),
                  "No configured playback route for topic '{}'.", channel.topic.topic);
    }
    return true;
}

// Waits until every configured route is ready or playback is stopped.
RouteMap ConnectRoutes(const RouteSetup& setup, const RouteChannelMap& routeChannels)
{
    RouteMap routes;
    RuntimeRegistry registry(setup.options.runtime_registry_path);
    bool waitingPrinted = false;
    while (!setup.control.IsStopped()) {
        TopicGraph graph;
        if (!setup.options.runtime_routes.empty()) {
            graph.ReplaceRuntimes(registry.DiscoverLocalRuntimes());
        }
        RouteMap candidateRoutes;
        if (AddCandidateRoutes(setup, routeChannels, graph, candidateRoutes)) {
            routes = std::move(candidateRoutes);
            break;
        }
        StopRoutes(candidateRoutes);
        if (!waitingPrinted && setup.event_callback) {
            setup.event_callback("Waiting for configured subscriber Runtime(s)...");
            waitingPrinted = true;
        }
        std::this_thread::sleep_for(ROUTE_RETRY_INTERVAL);
    }
    return routes;
}

void ReportRoutes(const RouteMap& routes, const BagPlayer::EventCallback& eventCallback)
{
    if (!eventCallback) {
        return;
    }
    for (const auto& [key, entries] : routes) {
        static_cast<void>(key);
        for (const auto& entry : entries) {
            if (entry.player_owned) {
                eventCallback("  " + entry.advertisement.topic.topic + " -> Player-owned publisher");
            } else {
                eventCallback("  " + entry.advertisement.topic.topic + " -> Runtime " + entry.advertisement.runtime_id +
                              " embedded publisher");
            }
        }
    }
}

struct PlaybackQueue {
    std::mutex mutex;
    std::condition_variable can_push;
    std::condition_variable can_pop;
    std::deque<BagMessage> messages;
    bool finished = false;
    bool stopped = false;
    std::exception_ptr error;
};

void ProduceMessages(const BagReader& reader, const BagReadOptions& readOptions, PlaybackQueue& queue,
                     const PlayerControl& control, size_t readAheadQueueSize)
{
    try {
        reader.ReadMessages(readOptions, [&control, &queue, readAheadQueueSize](BagMessage&& message) {
            std::unique_lock lock(queue.mutex);
            queue.can_push.wait(lock, [&control, &queue, readAheadQueueSize] {
                return queue.stopped || control.IsStopped() || queue.messages.size() < readAheadQueueSize;
            });
            if (queue.stopped || control.IsStopped()) {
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
}

// Returns false when playback is stopped or the producer has finished.
bool PopMessage(PlaybackQueue& queue, const PlayerControl& control, BagMessage& message)
{
    std::unique_lock lock(queue.mutex);
    queue.can_pop.wait(lock,
                       [&control, &queue] { return control.IsStopped() || !queue.messages.empty() || queue.finished; });
    if (control.IsStopped() || (queue.messages.empty() && queue.finished)) {
        return false;
    }
    message = std::move(queue.messages.front());
    queue.messages.pop_front();
    queue.can_push.notify_one();
    return true;
}

// Applies the topic remap to the message and returns the routes of its topic.
const std::vector<Route>& FindRoute(const RouteMap& routes, const std::map<std::string, std::string>& remaps,
                                    BagMessage& message)
{
    const auto remap = remaps.find(message.channel.topic.topic);
    if (remap != remaps.end()) {
        message.channel.topic.topic = remap->second;
    }
    const auto route = routes.find(TopicKey(message.channel.topic.topic, message.channel.topic.msg_type,
                                            message.channel.topic.serialization_type));
    MW_ASSERT(route != routes.end(), "No playback route for topic '{}'.", message.channel.topic.topic);
    return route->second;
}

ibmw::transport::SerializedMessage MakePlaybackOutput(BagMessage& message, const std::string& sessionId)
{
    return ibmw::transport::SerializedMessage{
        .topic = message.channel.topic,
        .identity = {.source_id = sessionId,
                     .publisher_id = "channel-" + std::to_string(message.channel.id),
                     .sequence = message.sequence},
        .publish_timestamp = message.publish_time,
        .receive_timestamp = message.log_time,
        .source_driver = "runtime-playback",
        .payload = std::move(message.payload)};
}

void PublishToRoute(const std::vector<Route>& route, const ibmw::transport::SerializedMessage& output,
                    const BagPlayer::TranscodeCallback& transcodeCallback,
                    const BagPlayer::PlayerPublishCallback& playerPublishCallback)
{
    for (size_t index = 0; index < route.size(); ++index) {
        auto copy = output;
        if (index + 1 != route.size()) {
            copy.payload = ibmw::transport::CopySerializedPayload(*output.payload);
        }
        const auto& target = route[index].advertisement;
        const bool exact = copy.topic.serialization_type == target.topic.serialization_type &&
                           copy.topic.schema.schema_hash == target.topic.schema.schema_hash;
        if (!exact) {
            MW_ASSERT(transcodeCallback, "No playback transcoder for topic '{}'.", target.topic.topic);
            copy = transcodeCallback(target, copy);
        } else {
            copy.topic = target.topic;
        }
        if (route[index].player_owned) {
            MW_ASSERT(playerPublishCallback, "Player publisher callback is unavailable.");
            playerPublishCallback(target, copy);
        } else {
            route[index].client->Publish(copy);
        }
    }
}

// Stops the producer and the routes, then reports the first error in order.
void FinishPlayback(PlaybackQueue& queue, std::thread& producer, RouteMap& routes, std::exception_ptr playbackError)
{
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

bool BagPlayer::WaitForMessageTime(uint64_t relativeNs, std::chrono::steady_clock::time_point& wallOrigin,
                                   std::chrono::steady_clock::time_point& pauseStarted)
{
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
    return !control_.IsStopped();
}

uint64_t BagPlayer::PlayOnce(uint64_t loopIndex)
{
    const auto& info = reader_.Info();
    const auto routeChannels = SelectRouteChannels(info, options_);
    RouteMap routes = ConnectRoutes(RouteSetup{.options = options_,
                                               .control = control_,
                                               .event_callback = event_callback_,
                                               .publisher_support_callback = player_publisher_support_callback_,
                                               .compatibility_callback = route_compatibility_callback_},
                                    routeChannels);
    if (control_.IsStopped()) {
        StopRoutes(routes);
        return 0;
    }
    ReportRoutes(routes, event_callback_);

    PlaybackQueue queue;
    const uint64_t offsetNs = static_cast<uint64_t>(options_.start_offset_seconds * 1000000000.0);
    const uint64_t playbackStartTimestamp = info.start_timestamp + offsetNs;
    BagReadOptions readOptions{.start_timestamp = playbackStartTimestamp, .topics = options_.topics};
    std::thread producer([this, &readOptions, &queue] {
        ProduceMessages(reader_, readOptions, queue, control_, options_.read_ahead_queue_size);
    });

    const std::string sessionId = PlaybackSessionId(loopIndex);
    auto wallOrigin = SteadyClock::now();
    auto pauseStarted = SteadyClock::time_point{};
    uint64_t published = 0;
    std::exception_ptr playbackError;
    try {
        while (!control_.IsStopped()) {
            BagMessage message;
            if (!PopMessage(queue, control_, message)) {
                break;
            }
            const auto relativeNs =
                static_cast<uint64_t>(static_cast<double>(message.log_time - playbackStartTimestamp) / options_.rate);
            if (!WaitForMessageTime(relativeNs, wallOrigin, pauseStarted)) {
                break;
            }

            const auto& route = FindRoute(routes, options_.remaps, message);
            const auto output = MakePlaybackOutput(message, sessionId);
            PublishToRoute(route, output, transcode_callback_, player_publish_callback_);
            ++published;
        }
    } catch (...) {
        playbackError = std::current_exception();
    }
    FinishPlayback(queue, producer, routes, playbackError);
    return published;
}

} // namespace ibmw::extensions::record_playback_extension
