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

#include "bag_command.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include "bag_options.h"
#include "base/exception.h"
#include "engine/engine.h"
#include "engine/transport/serialized_transport_driver.h"
#include "engine/runtime_graph/type_support_registry.h"
#include "nlohmann/json.hpp"
#include "engine/topic_io/runtime_tap_source.h"
#include "engine/topic_io/registry_subscription.h"
#include "engine/topic_io/transport_subscription_source.h"
#include "record_playback_ext/coordinator/bag_capture_planner.h"
#include "record_playback_ext/coordinator/dynamic_capture_controller.h"
#include "record_playback_ext/coordinator/recorder_coordinator.h"
#include "record_playback_ext/coordinator/record_topic_selector.h"
#include "record_playback_ext/coordinator/record_discovery.h"
#include "record_playback_ext/converter/bag_converter.h"
#include "engine/runtime_graph/topic_graph.h"
#include "record_playback_ext/player/player.h"
#include "engine/topic_io/runtime_tap_stream.h"
#include "record_playback_ext/storage/bag_reader_factory.h"
#include "record_playback_ext/storage/mcap_bag_reader.h"
#include "record_playback_ext/storage/mcap_storage.h"
#include "record_playback_ext/storage/storage_factory.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::record_playback_extension {

using bag_cli::ConvertCliOptions;
using bag_cli::InfoCliOptions;
using bag_cli::ParseConvertOptions;
using bag_cli::ParseInfoOptions;
using bag_cli::ParsePlayOptions;
using bag_cli::ParseRecordOptions;
using bag_cli::PlayCliOptions;
using bag_cli::PrintBagUsage;
using bag_cli::RecordCliOptions;
using ibmw::runtime::core::runtime_graph::TopicAdvertisement;
using ibmw::runtime::core::topic_io::RuntimeTapSource;
using ibmw::runtime::core::topic_io::TransportSubscriptionSource;
using ibmw::runtime::core::topic_io::UnixRuntimeTapClient;

namespace {

constexpr int BITS_PER_BYTE = 8;
constexpr size_t CDR_CLOCK_SEC_OFFSET = 4;
constexpr size_t CDR_CLOCK_NANOSEC_OFFSET = 8;
constexpr size_t CDR_CLOCK_PAYLOAD_BYTES = 12;
constexpr int MIN_BAG_ARGC = 2;
constexpr int EXIT_USAGE_ERROR = 2;
constexpr double NS_PER_SECOND = 1000000000.0;
constexpr std::chrono::milliseconds STOP_POLL_INTERVAL(20);

std::atomic<bool> g_stop_requested{false};
std::atomic<bool> g_snapshot_requested{false};
std::atomic<bool> g_pause_toggle_requested{false};

void BagSignalHandler(int signal)
{
    if (signal == SIGINT || signal == SIGTERM) {
        g_stop_requested = true;
    } else if (signal == SIGUSR1) {
        g_snapshot_requested = true;
    } else if (signal == SIGUSR2) {
        g_pause_toggle_requested = true;
    }
}

struct SignalGuard {
    struct sigaction old_int {};
    struct sigaction old_term {};
    struct sigaction old_usr1 {};
    struct sigaction old_usr2 {};

    SignalGuard()
    {
        struct sigaction action {};
        action.sa_handler = BagSignalHandler;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, &old_int);
        sigaction(SIGTERM, &action, &old_term);
        sigaction(SIGUSR1, &action, &old_usr1);
        sigaction(SIGUSR2, &action, &old_usr2);
    }

    ~SignalGuard()
    {
        sigaction(SIGINT, &old_int, nullptr);
        sigaction(SIGTERM, &old_term, nullptr);
        sigaction(SIGUSR1, &old_usr1, nullptr);
        sigaction(SIGUSR2, &old_usr2, nullptr);
    }
};

uint32_t CliLogLevel(std::string_view level)
{
    if (level == "debug") {
        return ibmw::common::util::kLogLevelDebug;
    }
    if (level == "info") {
        return ibmw::common::util::kLogLevelInfo;
    }
    if (level == "warn") {
        return ibmw::common::util::kLogLevelWarn;
    }
    if (level == "error") {
        return ibmw::common::util::kLogLevelError;
    }
    return ibmw::common::util::kLogLevelFatal;
}

class SimpleLoggerLevelGuard {
public:
    explicit SimpleLoggerLevelGuard(std::string_view level) : previous_(ibmw::common::util::SimpleLogger::GetLogLevel())
    {
        ibmw::common::util::SimpleLogger::SetLogLevel(CliLogLevel(level));
    }

    ~SimpleLoggerLevelGuard() { ibmw::common::util::SimpleLogger::SetLogLevel(previous_); }

private:
    uint32_t previous_;
};

uint32_t ReadClockUint32(const char* data, bool littleEndian)
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    uint32_t value = 0;
    for (size_t index = 0; index < sizeof(uint32_t); ++index) {
        const size_t significance = littleEndian ? index : sizeof(uint32_t) - 1 - index;
        value |= static_cast<uint32_t>(bytes[index]) << (significance * BITS_PER_BYTE);
    }
    return value;
}

std::optional<uint64_t> ExtractSimTime(const ibmw::transport::SerializedMessage& message)
{
    if (message.payload == nullptr) {
        return std::nullopt;
    }
    const std::string payload = message.payload->JoinToString();
    if (message.topic.serialization_type == "json") {
        try {
            const auto root = nlohmann::json::parse(payload);
            const auto& clock = root.contains("clock") ? root.at("clock") : root;
            if (clock.contains("nanoseconds")) {
                return clock.at("nanoseconds").get<uint64_t>();
            }
            if (clock.contains("timestamp")) {
                return clock.at("timestamp").get<uint64_t>();
            }
            const int64_t seconds = clock.at("sec").get<int64_t>();
            const uint64_t nanoseconds = clock.at("nanosec").get<uint64_t>();
            if (seconds < 0 || nanoseconds >= 1000000000ULL) {
                return std::nullopt;
            }
            return static_cast<uint64_t>(seconds) * 1000000000ULL + nanoseconds;
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    if ((message.topic.serialization_type == "cdr" || message.topic.serialization_type == "ros2") &&
        payload.size() >= CDR_CLOCK_PAYLOAD_BYTES) {
        const uint16_t encapsulation = (static_cast<uint16_t>(static_cast<unsigned char>(payload[0])) << 8) |
                                       static_cast<unsigned char>(payload[1]);
        const bool littleEndian = encapsulation == 0x0001 || encapsulation == 0x0003;
        const int32_t seconds =
            static_cast<int32_t>(ReadClockUint32(payload.data() + CDR_CLOCK_SEC_OFFSET, littleEndian));
        const uint32_t nanoseconds = ReadClockUint32(payload.data() + CDR_CLOCK_NANOSEC_OFFSET, littleEndian);
        if (seconds < 0 || nanoseconds >= 1000000000u) {
            return std::nullopt;
        }
        return static_cast<uint64_t>(seconds) * 1000000000ULL + nanoseconds;
    }
    return std::nullopt;
}

// Writes `root` to a new file in the temporary directory, created exclusively
// (O_EXCL, mode 0600) under an unpredictable name: another local user can
// neither plant a file or symlink at the path nor read the config (EXT-045).
std::filesystem::path WriteTemporaryConfig(const std::string& prefix, const YAML::Node& root, const char* what)
{
    std::stringstream text;
    text << root;
    const std::string data = text.str();
    constexpr int kSuffixLen = 5; // ".yaml"
    std::string path = (std::filesystem::temp_directory_path() / (prefix + "-XXXXXX.yaml")).string();
    const int fd = ::mkstemps(path.data(), kSuffixLen);
    const int createErrno = errno;
    MW_ASSERT(fd >= 0, "Cannot create temporary {} config: {}", what, std::strerror(createErrno));
    size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        written += static_cast<size_t>(n);
    }
    const bool ok = written == data.size() && ::close(fd) == 0;
    if (!ok) {
        if (written != data.size()) {
            ::close(fd);
        }
        ::unlink(path.c_str());
    }
    MW_ASSERT(ok, "Failed to write temporary {} config.", what);
    return path;
}

std::filesystem::path WriteRecorderConfig(const RecordConnection& connection, std::string logLevel)
{
    auto root = YAML::Clone(connection.runtime_config);
    std::transform(logLevel.begin(), logLevel.end(), logLevel.begin(),
                   [](unsigned char value) { return static_cast<char>(std::toupper(value)); });
    root["ibmw"]["logging"]["core_level"] = logLevel;
    YAML::Node backend;
    backend["type"] = "console";
    root["ibmw"]["logging"]["backends"].push_back(backend);
    return WriteTemporaryConfig("ibmw-bag-recorder", root, "Recorder");
}

using PlaybackDriverSet = std::set<std::string>;

struct PlaybackRoute {
    PlaybackDriverSet drivers;
    std::optional<std::string> runtime_id;
    ibmw::transport::QosDescriptor configured_qos;
};

using PlaybackRouteMap = std::unordered_map<std::string, PlaybackRoute>;

struct ResolvedPlaybackConfig {
    PlaybackRouteMap routes;
    std::filesystem::path runtime_registry_path = ibmw::extension::DefaultRuntimeRegistryPath();
};

std::string PlaybackTopicKey(const ibmw::transport::TopicDescriptor& topic)
{
    return topic.topic + '\0' + topic.msg_type + '\0' + topic.serialization_type;
}

PlaybackDriverSet ResolvePlaybackDrivers(const YAML::Node& publishers, std::string_view topic)
{
    if (!publishers || publishers.IsNull()) {
        return {};
    }
    MW_ASSERT(publishers.IsSequence(), "ibmw.messaging.publishers must be a sequence.");
    for (const auto& publisher : publishers) {
        MW_ASSERT(publisher.IsMap() && publisher["topic"] && publisher["enable_drivers"],
                  "Each playback publisher rule requires topic and enable_drivers.");
        const std::string expression = publisher["topic"].as<std::string>();
        try {
            if (!std::regex_match(topic.begin(), topic.end(), std::regex(expression, std::regex::ECMAScript))) {
                continue;
            }
        } catch (const std::exception& error) {
            MW_ASSERT(false, "Invalid playback publisher regex '{}': {}.", expression, error.what());
        }
        const auto configured = publisher["enable_drivers"].as<std::vector<std::string>>();
        return PlaybackDriverSet(configured.begin(), configured.end());
    }
    return {};
}

std::optional<std::string> ResolvePlaybackRuntime(const YAML::Node& runtimeRoutes, std::string_view topic)
{
    if (!runtimeRoutes || runtimeRoutes.IsNull()) {
        return std::nullopt;
    }
    MW_ASSERT(runtimeRoutes.IsSequence(), "ibmw.bag_playback.runtime_routes must be a sequence.");
    for (const auto& route : runtimeRoutes) {
        MW_ASSERT(route.IsMap() && route["topic"] && route["runtime_id"],
                  "Each Runtime playback route requires topic and runtime_id.");
        const std::string expression = route["topic"].as<std::string>();
        try {
            if (!std::regex_match(topic.begin(), topic.end(), std::regex(expression, std::regex::ECMAScript))) {
                continue;
            }
        } catch (const std::exception& error) {
            MW_ASSERT(false, "Invalid Runtime playback regex '{}': {}.", expression, error.what());
        }
        const std::string runtimeId = route["runtime_id"].as<std::string>();
        MW_ASSERT(!runtimeId.empty(), "Runtime playback route '{}' has an empty runtime_id.", expression);
        return runtimeId;
    }
    return std::nullopt;
}

ibmw::transport::QosDescriptor ResolveConfiguredDdsQos(const YAML::Node& drivers, std::string_view topic)
{
    ibmw::transport::QosDescriptor result;
    if (!drivers || drivers.IsNull()) {
        return result;
    }
    MW_ASSERT(drivers.IsSequence(), "ibmw.messaging.drivers must be a sequence.");
    for (const auto& driver : drivers) {
        if (!driver["type"] || driver["type"].as<std::string>() != "dds") {
            continue;
        }
        const YAML::Node options = driver["options"];
        MW_ASSERT(!options.IsDefined() || options.IsNull() || options.IsMap(), "DDS playback options must be a map.");
        const YAML::Node publishers = options.IsDefined() && !options.IsNull() ? options["publishers"] : YAML::Node{};
        if (!publishers || publishers.IsNull()) {
            return result;
        }
        MW_ASSERT(publishers.IsSequence(), "DDS playback publishers must be a sequence.");
        for (const auto& publisher : publishers) {
            MW_ASSERT(publisher.IsMap() && publisher["topic"], "Each DDS playback publisher requires a topic.");
            const std::string expression = publisher["topic"].as<std::string>();
            bool matches = false;
            try {
                matches = std::regex_match(topic.begin(), topic.end(), std::regex(expression, std::regex::ECMAScript));
            } catch (const std::exception& error) {
                MW_ASSERT(false, "Invalid DDS playback publisher regex '{}': {}.", expression, error.what());
            }
            const YAML::Node qos = publisher["qos"];
            if (!matches || !qos.IsDefined() || qos.IsNull()) {
                continue;
            }
            MW_ASSERT(qos.IsMap(), "DDS playback QoS for '{}' must be a map.", expression);
            for (const auto& policy : qos) {
                MW_ASSERT(policy.second.IsScalar(), "DDS playback QoS policy '{}' must be a scalar.",
                          policy.first.as<std::string>());
                result.policies[policy.first.as<std::string>()] = policy.second.as<std::string>();
            }
            return result;
        }
        return result;
    }
    return result;
}

ibmw::transport::QosDescriptor MergePlaybackQos(ibmw::transport::QosDescriptor recorded,
                                                const ibmw::transport::QosDescriptor& configured)
{
    for (const auto& [policy, value] : configured.policies) {
        recorded.policies[policy] = value;
    }
    return recorded;
}

bool HasYamlValue(const YAML::Node& node)
{
    return node.IsDefined() && !node.IsNull();
}

// ibmw.runtime_graph.registry_path wins over ibmw.bag_playback.runtime_registry_path.
void ResolveRuntimeRegistryPath(const YAML::Node& runtimeGraph, const YAML::Node& bagPlayback,
                                std::filesystem::path& registryPath)
{
    if (HasYamlValue(runtimeGraph) && HasYamlValue(runtimeGraph["registry_path"])) {
        registryPath = runtimeGraph["registry_path"].as<std::string>();
        MW_ASSERT(!registryPath.empty(), "ibmw.runtime_graph.registry_path cannot be empty.");
        return;
    }
    if (HasYamlValue(bagPlayback) && HasYamlValue(bagPlayback["runtime_registry_path"])) {
        registryPath = bagPlayback["runtime_registry_path"].as<std::string>();
        MW_ASSERT(!registryPath.empty(), "ibmw.bag_playback.runtime_registry_path cannot be empty.");
    }
}

ResolvedPlaybackConfig ResolvePlaybackConfig(const std::filesystem::path& configPath,
                                             const std::vector<BagChannelInfo>& channels)
{
    ResolvedPlaybackConfig result;
    const YAML::Node root = YAML::LoadFile(configPath.string());
    MW_ASSERT(root.IsMap() && root["ibmw"] && root["ibmw"].IsMap(), "Player config must contain an 'ibmw' map.");
    const YAML::Node ibmw = root["ibmw"];
    const YAML::Node messaging = ibmw["messaging"];
    MW_ASSERT(!HasYamlValue(messaging) || messaging.IsMap(), "ibmw.messaging must be a map.");
    const bool hasMessaging = HasYamlValue(messaging);
    const YAML::Node publishers = hasMessaging ? messaging["publishers"] : YAML::Node{};
    const YAML::Node bagPlayback = ibmw["bag_playback"];
    MW_ASSERT(!HasYamlValue(bagPlayback) || bagPlayback.IsMap(), "ibmw.bag_playback must be a map.");
    const YAML::Node runtimeRoutes = HasYamlValue(bagPlayback) ? bagPlayback["runtime_routes"] : YAML::Node{};
    const YAML::Node runtimeGraph = ibmw["runtime_graph"];
    MW_ASSERT(!HasYamlValue(runtimeGraph) || runtimeGraph.IsMap(), "ibmw.runtime_graph must be a map.");
    ResolveRuntimeRegistryPath(runtimeGraph, bagPlayback, result.runtime_registry_path);
    for (const auto& channel : channels) {
        auto drivers = ResolvePlaybackDrivers(publishers, channel.topic.topic);
        MW_ASSERT(!drivers.contains("local"),
                  "Playback topic '{}' cannot use the local driver directly; configure "
                  "ibmw.bag_playback.runtime_routes with a runtime_id.",
                  channel.topic.topic);
        auto runtimeId = ResolvePlaybackRuntime(runtimeRoutes, channel.topic.topic);
        MW_ASSERT(!drivers.empty() || runtimeId.has_value(), "Player config has no route for topic '{}'.",
                  channel.topic.topic);
        result.routes.try_emplace(
            PlaybackTopicKey(channel.topic),
            PlaybackRoute{.drivers = std::move(drivers),
                          .runtime_id = std::move(runtimeId),
                          .configured_qos = ResolveConfiguredDdsQos(hasMessaging ? messaging["drivers"] : YAML::Node{},
                                                                    channel.topic.topic)});
    }
    return result;
}

bool SupportsDdsSerializedPlayback(const BagChannelInfo& channel)
{
    const bool nativeType = channel.topic.msg_type.starts_with("dds:") || channel.topic.msg_type.starts_with("ros2:");
    return nativeType && (channel.topic.serialization_type == "cdr" ||
                          (channel.topic.msg_type.starts_with("ros2:") && channel.topic.serialization_type == "ros2"));
}

std::string ExactTopicRegex(std::string_view topic)
{
    constexpr std::string_view special = R"(\.^$|()[]*+?{})";
    constexpr size_t escapedCharExpansion = 2;
    std::string result;
    result.reserve(topic.size() * escapedCharExpansion);
    for (const char value : topic) {
        if (special.find(value) != std::string_view::npos) {
            result.push_back('\\');
        }
        result.push_back(value);
    }
    return result;
}

// Relative extension paths of the source config are resolved against its directory.
void AbsolutizeExtensionPaths(YAML::Node& ibmw, const std::filesystem::path& sourcePath)
{
    if (!ibmw["extensions"] || !ibmw["extensions"]["items"]) {
        return;
    }
    for (auto extension : ibmw["extensions"]["items"]) {
        if (!extension["path"]) {
            continue;
        }
        std::filesystem::path path = extension["path"].as<std::string>();
        if (path.is_relative() && path.has_parent_path()) {
            extension["path"] = std::filesystem::absolute(sourcePath.parent_path() / path).lexically_normal().string();
        }
    }
}

// Adds one bus publisher rule per routed channel that is not published
// natively by DDS; returns the topics routed to ROS 2.
std::set<std::string> AddPlayerBusPublishers(YAML::Node& messaging, const std::vector<BagChannelInfo>& channels,
                                             const PlaybackRouteMap& routes)
{
    messaging["publishers"] = YAML::Node(YAML::NodeType::Sequence);
    std::set<std::string> ros2Topics;
    for (const auto& channel : channels) {
        const auto route = routes.find(PlaybackTopicKey(channel.topic));
        if (route == routes.end()) {
            continue;
        }
        PlaybackDriverSet busDrivers = route->second.drivers;
        if (SupportsDdsSerializedPlayback(channel)) {
            busDrivers.erase("dds");
        }
        if (route->second.drivers.contains("ros2")) {
            ros2Topics.emplace(channel.topic.topic);
        }
        if (busDrivers.empty()) {
            continue;
        }
        YAML::Node publisher;
        publisher["topic"] = ExactTopicRegex(channel.topic.topic);
        publisher["enable_drivers"] = std::vector<std::string>(busDrivers.begin(), busDrivers.end());
        messaging["publishers"].push_back(publisher);
    }
    if (messaging["publishers"].size() == 0) {
        messaging.remove("publishers");
    }
    return ros2Topics;
}

// ROS 2 drivers publish the played topics serialized, ahead of the configured rules.
void AddRos2SerializedPublishers(YAML::Node& messaging, const std::set<std::string>& ros2Topics)
{
    if (ros2Topics.empty() || !messaging["drivers"] || !messaging["drivers"].IsSequence()) {
        return;
    }
    for (auto driver : messaging["drivers"]) {
        if (!driver["type"] || driver["type"].as<std::string>() != "ros2") {
            continue;
        }
        YAML::Node options = driver["options"] ? driver["options"] : YAML::Node(YAML::NodeType::Map);
        YAML::Node publishers(YAML::NodeType::Sequence);
        for (const auto& topic : ros2Topics) {
            YAML::Node publisher;
            publisher["topic"] = ExactTopicRegex(topic);
            publisher["use_serialized"] = true;
            publishers.push_back(publisher);
        }
        if (options["publishers"] && options["publishers"].IsSequence()) {
            for (const auto& publisher : options["publishers"]) {
                publishers.push_back(YAML::Clone(publisher));
            }
        }
        options["publishers"] = publishers;
        driver["options"] = options;
    }
}

std::filesystem::path WritePlayerConfig(const std::filesystem::path& sourcePath,
                                        const std::vector<BagChannelInfo>& channels, const PlaybackRouteMap& routes,
                                        std::string logLevel)
{
    const YAML::Node source = YAML::LoadFile(sourcePath.string());
    const YAML::Node sourceIbmw = source["ibmw"];

    YAML::Node root;
    YAML::Node ibmw = root["ibmw"];
    for (const std::string_view key :
         {"config", "extensions", "main_loop", "watchdog", "scheduling", "logging", "memory", "runtime_graph"}) {
        if (sourceIbmw[std::string(key)]) {
            ibmw[std::string(key)] = YAML::Clone(sourceIbmw[std::string(key)]);
        }
    }
    // The Player-owned publisher Engine is an internal helper; Runtime route
    // discovery is performed by the CLI process itself.  Disable registration
    // even when the source config did not define a runtime_graph section.
    ibmw["runtime_graph"]["enabled"] = false;
    ibmw["runtime_graph"].remove("type_support_pkgs");
    ibmw["runtime_graph"]["runtime_id"] = "ibmw-bag-player-" + std::to_string(::getpid());
    AbsolutizeExtensionPaths(ibmw, sourcePath);
    std::transform(logLevel.begin(), logLevel.end(), logLevel.begin(),
                   [](unsigned char value) { return static_cast<char>(std::toupper(value)); });
    ibmw["logging"]["core_level"] = logLevel;

    YAML::Node messaging = YAML::Clone(sourceIbmw["messaging"]);
    messaging.remove("subscribers");
    const std::set<std::string> ros2Topics = AddPlayerBusPublishers(messaging, channels, routes);
    AddRos2SerializedPublishers(messaging, ros2Topics);
    ibmw["messaging"] = messaging;

    return WriteTemporaryConfig("ibmw-bag-player", root, "Player");
}

void LoadPlayerTypeSupportPackages(const std::filesystem::path& configPath,
                                   runtime::core::runtime_graph::TypeSupportRegistry& registry)
{
    if (configPath.empty()) {
        return;
    }
    const YAML::Node root = YAML::LoadFile(configPath.string());
    YAML::Node packages = root["ibmw"] && root["ibmw"]["runtime_graph"]
                              ? root["ibmw"]["runtime_graph"]["type_support_pkgs"]
                              : YAML::Node{};
    if ((!packages || packages.IsNull()) && root["ibmw"] && root["ibmw"]["bag_playback"]) {
        packages.reset(root["ibmw"]["bag_playback"]["type_support_pkgs"]);
    }
    if (!packages || packages.IsNull()) {
        return;
    }
    MW_ASSERT(packages.IsSequence(), "ibmw.runtime_graph.type_support_pkgs must be a sequence.");
    for (const auto& package : packages) {
        std::filesystem::path path = package.IsScalar() ? package.as<std::string>() : package["path"].as<std::string>();
        MW_ASSERT(!path.empty(), "Player TypeSupport path cannot be empty.");
        if (path.is_relative()) {
            path = configPath.parent_path() / path;
        }
        registry.Load(path.lexically_normal().string());
    }
}

std::shared_ptr<ibmw::util::BufferArrayView> MakeOwnedPayload(std::string payload)
{
    auto storage = std::make_shared<std::string>(std::move(payload));
    auto* view = new ibmw::util::BufferArrayView(storage->data(), storage->size());
    return std::shared_ptr<ibmw::util::BufferArrayView>(
        view, [storage](const ibmw::util::BufferArrayView* ptr) { delete ptr; });
}

bool CanTranscodePlayback(runtime::core::runtime_graph::TypeSupportRegistry& registry, const BagChannelInfo& channel,
                          const TopicAdvertisement& advertisement)
{
    if (channel.topic.msg_type != advertisement.topic.msg_type ||
        channel.topic.serialization_type == advertisement.topic.serialization_type ||
        advertisement.type_support_package.empty()) {
        return false;
    }
    try {
        registry.Load(advertisement.type_support_package);
        const auto typeSupport = registry.Find(channel.topic.msg_type);
        return typeSupport && typeSupport.CheckSerializationTypeSupported(channel.topic.serialization_type) &&
               typeSupport.CheckSerializationTypeSupported(advertisement.topic.serialization_type) &&
               advertisement.topic.schema.type_name == advertisement.topic.msg_type &&
               advertisement.topic.schema.serialization_type == advertisement.topic.serialization_type &&
               advertisement.topic.schema.schema_hash ==
                   ibmw::util::ComputeSchemaHash(advertisement.topic.schema.schema_data);
    } catch (const std::exception&) {
        return false;
    }
}

ibmw::transport::SerializedMessage TranscodePlaybackMessage(runtime::core::runtime_graph::TypeSupportRegistry& registry,
                                                            const TopicAdvertisement& advertisement,
                                                            const ibmw::transport::SerializedMessage& message)
{
    MW_ASSERT(message.payload != nullptr, "Cannot transcode a null playback payload for '{}'.", message.topic.topic);
    registry.Load(advertisement.type_support_package);
    const auto typeSupport = registry.Find(message.topic.msg_type);
    MW_ASSERT(typeSupport && message.topic.msg_type == advertisement.topic.msg_type &&
                  message.topic.serialization_type != advertisement.topic.serialization_type &&
                  typeSupport.CheckSerializationTypeSupported(message.topic.serialization_type) &&
                  typeSupport.CheckSerializationTypeSupported(advertisement.topic.serialization_type),
              "TypeSupport cannot transcode topic '{}' from '{}' to '{}'.", message.topic.topic,
              message.topic.serialization_type, advertisement.topic.serialization_type);
    auto object = typeSupport.CreateSharedPtr();
    MW_ASSERT(typeSupport.Deserialize(message.topic.serialization_type, *message.payload->NativeHandle(), object.get()),
              "Playback deserialization failed for topic '{}' format '{}'.", message.topic.topic,
              message.topic.serialization_type);
    std::string converted = typeSupport.SimpleSerialize(advertisement.topic.serialization_type, object.get());
    MW_ASSERT(!converted.empty(), "Playback serialization failed for topic '{}' format '{}'.",
              advertisement.topic.topic, advertisement.topic.serialization_type);
    auto output = message;
    output.topic = advertisement.topic;
    output.payload = MakeOwnedPayload(std::move(converted));
    return output;
}

class TemporaryFileGuard {
public:
    explicit TemporaryFileGuard(std::filesystem::path path) : path_(std::move(path)) {}
    ~TemporaryFileGuard()
    {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

private:
    std::filesystem::path path_;
};

class EngineGuard {
public:
    explicit EngineGuard(std::unique_ptr<runtime::core::Engine> engine) : engine_(std::move(engine)) {}
    ~EngineGuard() { Stop(); }

    runtime::core::Engine& Get() { return *engine_; }
    void SetFuture(std::future<void> future) { future_ = std::move(future); }
    void Stop()
    {
        if (!engine_) {
            return;
        }
        engine_->Shutdown();
        if (future_.valid()) {
            future_.wait();
        }
        engine_.reset();
    }

private:
    std::unique_ptr<runtime::core::Engine> engine_;
    std::future<void> future_;
};

class PlayerOwnedPublisherRegistry {
public:
    PlayerOwnedPublisherRegistry(runtime::core::transport::TransportBus& transportBus,
                                 runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry)
        : transport_bus_(transportBus), type_support_registry_(typeSupportRegistry)
    {
        for (auto* driver : transport_bus_.GetUsedTransportDriver()) {
            drivers_.emplace(std::string(driver->Name()), driver);
        }
    }

    void Register(const BagChannelInfo& channel, const PlaybackDriverSet& requestedDrivers,
                  const ibmw::transport::QosDescriptor& configuredQos)
    {
        const std::string key = PlaybackTopicKey(channel.topic);
        if (entries_.contains(key)) {
            return;
        }

        Entry entry;
        for (const auto& driver : requestedDrivers) {
            MW_ASSERT(driver != "local" && drivers_.contains(driver),
                      "Player config does not initialize driver '{}' for topic '{}'.", driver, channel.topic.topic);
        }

        if (requestedDrivers.contains("dds")) {
            RegisterDirectDdsPublisher(channel, configuredQos, entry);
        }

        for (const auto& driver : requestedDrivers) {
            if (driver != "dds") {
                entry.bus_publish = true;
            }
        }
        if (entry.bus_publish) {
            RegisterBusPublisher(channel, entry);
        }

        MW_ASSERT(entry.transport_info != nullptr || !entry.direct_publishers.empty(),
                  "No external playback driver is configured for topic '{}'.", channel.topic.topic);
        entries_.emplace(key, std::move(entry));
    }

    bool Supports(const TopicAdvertisement& advertisement) const
    {
        return entries_.contains(PlaybackTopicKey(advertisement.topic));
    }

    void Publish(const TopicAdvertisement& advertisement, const ibmw::transport::SerializedMessage& message) const
    {
        const auto entry = entries_.find(PlaybackTopicKey(advertisement.topic));
        MW_ASSERT(entry != entries_.end(), "No Player-owned publisher for topic '{}'.", advertisement.topic.topic);
        MW_ASSERT(message.payload != nullptr, "Playback payload is null for topic '{}'.", advertisement.topic.topic);
        for (const auto& publisher : entry->second.direct_publishers) {
            MW_ASSERT(publisher.driver->SendSerialized(publisher.handle, message),
                      "Serialized playback publish failed for topic '{}'.", advertisement.topic.topic);
        }
        if (entry->second.transport_info == nullptr) {
            return;
        }

        ibmw::transport::Context context;
        context.SetSerializationType(message.topic.serialization_type);
        runtime::core::transport::MessageFrame frame{
            .info = *entry->second.transport_info, .msg_ptr = nullptr, .ctx_ref = context};
        frame.serialization_cache.emplace(message.topic.serialization_type, message.payload);
        transport_bus_.Send(std::move(frame));
    }

    bool WaitForAcknowledgments(std::chrono::milliseconds timeout) const
    {
        std::set<runtime::core::transport::SerializedTransportDriverV2*> drivers;
        for (const auto& [key, entry] : entries_) {
            static_cast<void>(key);
            for (const auto& publisher : entry.direct_publishers) {
                drivers.emplace(publisher.driver);
            }
        }
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (auto* driver : drivers) {
            const auto now = std::chrono::steady_clock::now();
            const auto remaining = now >= deadline
                                       ? std::chrono::milliseconds::zero()
                                       : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            if (!driver->WaitForSerializedAcknowledgments(remaining)) {
                return false;
            }
        }
        return true;
    }

private:
    struct DirectPublisher {
        runtime::core::transport::SerializedTransportDriverV2* driver = nullptr;
        runtime::core::transport::SerializedPublisherHandle handle;
    };

    struct Entry {
        const runtime::core::transport::TransportInfo* transport_info = nullptr;
        bool bus_publish = false;
        std::vector<DirectPublisher> direct_publishers;
    };

    void RegisterDirectDdsPublisher(const BagChannelInfo& channel, const ibmw::transport::QosDescriptor& configuredQos,
                                    Entry& entry)
    {
        MW_ASSERT(SupportsDdsSerializedPlayback(channel),
                  "DDS cannot publish stored type '{}' with serialization '{}' for "
                  "topic '{}' without a native serialized publisher.",
                  channel.topic.msg_type, channel.topic.serialization_type, channel.topic.topic);
        auto* serializedDriver =
            dynamic_cast<runtime::core::transport::SerializedTransportDriverV2*>(drivers_.at("dds"));
        MW_ASSERT(serializedDriver != nullptr, "Configured DDS driver has no serialized playback capability.");
        auto topic = channel.topic;
        topic.qos = MergePlaybackQos(std::move(topic.qos), configuredQos);
        const auto handle = serializedDriver->RegisterSerializedPublisher({.topic = std::move(topic)});
        MW_ASSERT(handle, "DDS serialized publisher registration failed for topic '{}'.", channel.topic.topic);
        entry.direct_publishers.emplace_back(DirectPublisher{.driver = serializedDriver, .handle = handle});
    }

    void RegisterBusPublisher(const BagChannelInfo& channel, Entry& entry)
    {
        const auto typeSupport = type_support_registry_.Find(channel.topic.msg_type);
        std::string packagePath = type_support_registry_.PackagePath(channel.topic.msg_type);
        if (packagePath.empty()) {
            packagePath = "ibmw-bag-player";
        }
        const std::string moduleName = "ibmw-bag-player-" + channel.topic.serialization_type;
        runtime::core::transport::SendTypeWrapper wrapper;
        wrapper.info = runtime::core::transport::TransportInfo{.msg_type = channel.topic.msg_type,
                                                               .topic_name = channel.topic.topic,
                                                               .pkg_path = packagePath,
                                                               .module_name = moduleName,
                                                               .msg_type_support_ref = typeSupport};
        MW_ASSERT(transport_bus_.RegisterSendType(std::move(wrapper)),
                  "Player publisher registration failed for topic '{}'.", channel.topic.topic);
        const auto* registered = transport_bus_.GetTransportCatalog()->GetSendTypeWrapperPtr(
            channel.topic.msg_type, channel.topic.topic, packagePath, moduleName);
        MW_ASSERT(registered != nullptr, "Cannot resolve Player publisher for topic '{}'.", channel.topic.topic);
        entry.transport_info = &registered->info;
    }

    runtime::core::transport::TransportBus& transport_bus_;
    runtime::core::runtime_graph::TypeSupportRegistry& type_support_registry_;
    std::unordered_map<std::string, runtime::core::transport::TransportDriver*> drivers_;
    std::unordered_map<std::string, Entry> entries_;
};

std::string FormatDuration(uint64_t nanoseconds)
{
    const uint64_t seconds = nanoseconds / 1000000000ULL;
    const uint64_t remainder = nanoseconds % 1000000000ULL;
    constexpr int nanosecondDigits = 9;
    std::ostringstream output;
    output << seconds << '.' << std::setw(nanosecondDigits) << std::setfill('0') << remainder << 's';
    return output.str();
}

void PrintBagSummary(const BagInfo& info)
{
    std::cout << "Files:             " << info.files.size() << '\n';
    std::cout << "Bag size:          " << info.total_size << " B\n";
    std::cout << "Storage id:        " << info.storage_id << '\n';
    std::cout << "Bag version:       " << info.version << '\n';
    std::cout << "Duration:          " << FormatDuration(info.Duration()) << '\n';
    std::cout << "Start:             " << info.start_timestamp << " ns\n";
    std::cout << "End:               " << info.end_timestamp << " ns\n";
    std::cout << "Messages:          " << info.message_count << '\n';
    std::cout << "Closed cleanly:    " << (info.closed_cleanly ? "yes" : "no") << '\n';
    std::cout << "Dropped messages:  " << info.dropped_message_count << '\n';
    std::cout << "Duplicate copies:  " << info.duplicate_message_count << '\n';
    if (!info.error_message.empty()) {
        std::cout << "Recording error:    " << info.error_message << '\n';
    }
    std::cout << "Compression:       " << info.compression_mode;
    if (!info.compression_format.empty()) {
        std::cout << '/' << info.compression_format;
    }
    std::cout << "\n\n";
}

void PrintFileInformation(const BagInfo& info)
{
    std::cout << "File information:\n";
    for (const auto& file : info.files) {
        std::cout << "  " << file.path.filename().string() << "  size=" << file.size;
        std::cout << " messages=" << file.message_count << " compression=" << file.compression;
        if (!file.split_reason.empty()) {
            std::cout << " split_reason=" << file.split_reason;
        }
        std::cout << '\n';
    }
}

void PrintTopicInformation(const BagInfo& info)
{
    std::cout << "\nTopic information:\n";
    for (const auto& channel : info.channels) {
        std::cout << "  Topic: " << channel.topic.topic << '\n';
        std::cout << "    Type: " << channel.topic.msg_type << '\n';
        std::cout << "    Messages: " << channel.message_count << '\n';
        std::cout << "    Serialization: " << channel.topic.serialization_type << '\n';
        std::cout << "    QoS:";
        if (channel.topic.qos.Empty()) {
            std::cout << " {}\n";
            continue;
        }
        std::cout << '\n';
        for (const auto& [policy, value] : channel.topic.qos.policies) {
            std::cout << "      " << policy << ": " << value << '\n';
        }
    }
}

void PrintSchemaInformation(const BagInfo& info)
{
    std::cout << "\nSchema information:\n";
    for (const auto& schema : info.schemas) {
        std::cout << "  " << schema.descriptor.schema_name << " encoding=" << schema.descriptor.schema_encoding;
        std::cout << " hash=" << schema.descriptor.schema_hash << " size=" << schema.descriptor.schema_data.size();
        std::cout << " valid=" << (schema.hash_valid ? "yes" : "no") << '\n';
    }
}

// A cleanly closed version-1 bag whose files exist with the recorded sizes and message counts.
bool FilesArePlayable(const BagInfo& info)
{
    bool playable = info.closed_cleanly && info.version == 1 && !info.files.empty();
    uint64_t fileMessageCount = 0;
    for (const auto& file : info.files) {
        playable = playable && std::filesystem::is_regular_file(file.path) &&
                   file.size == std::filesystem::file_size(file.path);
        fileMessageCount += file.message_count;
    }
    return playable && fileMessageCount == info.message_count;
}

bool SchemasArePlayable(const BagInfo& info)
{
    return std::all_of(info.schemas.begin(), info.schemas.end(), [](const BagSchemaInfo& schema) {
        return schema.hash_valid && !schema.descriptor.type_name.empty() &&
               !schema.descriptor.serialization_type.empty() && !schema.descriptor.schema_name.empty() &&
               !schema.descriptor.schema_encoding.empty() && !schema.descriptor.schema_data.empty() &&
               !schema.descriptor.schema_hash.empty();
    });
}

bool ChannelIsPlayable(const BagChannelInfo& channel)
{
    return !channel.topic.topic.empty() && !channel.topic.msg_type.empty() &&
           !channel.topic.serialization_type.empty() && channel.topic.msg_type == channel.topic.schema.type_name &&
           channel.topic.serialization_type == channel.topic.schema.serialization_type &&
           channel.topic.schema.schema_hash == ibmw::util::ComputeSchemaHash(channel.topic.schema.schema_data);
}

bool ChannelsArePlayable(const BagInfo& info)
{
    uint64_t channelMessageCount = 0;
    bool playable = true;
    for (const auto& channel : info.channels) {
        channelMessageCount += channel.message_count;
        playable = playable && ChannelIsPlayable(channel);
    }
    return playable && channelMessageCount == info.message_count && (info.message_count == 0 || !info.channels.empty());
}

// Reads the whole bag: every message needs a payload and the count must match.
bool ReadsAllMessages(BagReader& reader, uint64_t expectedCount, std::string& playbackError)
{
    bool payloadsPresent = true;
    uint64_t readableMessageCount = 0;
    try {
        reader.ReadMessages({}, [&payloadsPresent, &readableMessageCount](BagMessage&& message) {
            if (message.payload == nullptr) {
                payloadsPresent = false;
                return false;
            }
            ++readableMessageCount;
            return true;
        });
        return payloadsPresent && readableMessageCount == expectedCount;
    } catch (const std::exception& error) {
        playbackError = error.what();
        return false;
    }
}

int RunInfo(int argc, const char* const * argv)
{
    const auto options = ParseInfoOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }
    auto reader = CreateBagReader(options.bag_path, ReaderOpenOptions{.expected_storage_id = options.storage_id});
    const auto& info = reader->Info();

    PrintBagSummary(info);
    PrintFileInformation(info);
    PrintTopicInformation(info);
    bool playable = FilesArePlayable(info);
    PrintSchemaInformation(info);
    playable = playable && SchemasArePlayable(info) && ChannelsArePlayable(info);

    std::string playbackError;
    if (playable) {
        playable = ReadsAllMessages(*reader, info.message_count, playbackError);
    }
    if (!playbackError.empty()) {
        std::cout << "Playback validation error: " << playbackError << '\n';
    }
    std::cout << "\nComplete playback: " << (playable ? "yes" : "no") << '\n';
    return playable ? 0 : 1;
}

int RunConvert(int argc, const char* const * argv)
{
    const auto options = ParseConvertOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }

    const auto result = ConvertBag(BagConvertOptions{
        .input_path = options.input,
        .input_format = options.input_format,
        .output_format = options.output_format,
        .input_storage_id = options.input_storage_id,
        .input_storage_config_file = options.input_storage_config_file,
        .output = {.output_path = options.output,
                   .storage_id = options.storage_id,
                   .max_bag_size = options.max_bag_size,
                   .max_bag_duration_ns = static_cast<uint64_t>(options.max_bag_duration_seconds * 1000000000.0),
                   .compression_mode = options.compression_mode,
                   .compression_format = options.compression_format,
                   .compression_queue_size = options.compression_queue_size,
                   .compression_threads = options.compression_threads == 0
                                              ? std::max<size_t>(1, std::thread::hardware_concurrency())
                                              : options.compression_threads,
                   .storage_preset_profile = options.storage_preset_profile,
                   .storage_config_file = options.storage_config_file}});

    MW_ASSERT(result.input_message_count == result.output_message_count,
              "Converted message count {} does not match input message count {}.", result.output_message_count,
              result.input_message_count);
    std::cout << "Converted " << result.output_message_count << " message(s), " << result.channel_count;
    std::cout << " channel(s), and " << result.schema_count << " schema(s) from " << result.input_storage_id << " to ";
    std::cout << result.output_storage_id << " at '" << result.output_path.string() << "'.\n";
    if (!result.input_closed_cleanly) {
        std::cout << "Warning: the input bag was not closed cleanly.\n";
    }
    return 0;
}

// While a bag plays, the main, keyboard, signal and player threads all print:
// each line is composed first and written whole under one lock.
void PrintPlaybackLine(std::string_view line)
{
    static std::mutex mutex;
    std::string text;
    text.reserve(line.size() + 1);
    text.append(line).push_back('\n');
    const std::lock_guard lock(mutex);
    std::cout << text;
}

std::string PlaybackPauseMessage(const PlayerControl& control)
{
    return control.IsPaused() ? "Playback paused." : "Playback resumed.";
}

class KeyboardControlGuard {
public:
    KeyboardControlGuard(PlayerControl& control, bool disabled) : control_(control)
    {
        const bool interactive = ::isatty(STDIN_FILENO) != 0;
        if (disabled || !interactive) {
            return;
        }
        MW_ASSERT(::tcgetattr(STDIN_FILENO, &old_termios_) == 0, "Cannot read terminal settings.");
        auto raw = old_termios_;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        MW_ASSERT(::tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0, "Cannot enable keyboard controls.");
        terminal_changed_ = true;
        running_ = true;
        thread_ = std::thread([this] {
            while (running_.load() && !control_.IsStopped()) {
                pollfd descriptor{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
                constexpr int stdinPollTimeoutMs = 100;
                if (::poll(&descriptor, 1, stdinPollTimeoutMs) <= 0 || (descriptor.revents & POLLIN) == 0) {
                    continue;
                }
                char input = 0;
                if (::read(STDIN_FILENO, &input, 1) == 1 && input == ' ') {
                    control_.TogglePause();
                    PrintPlaybackLine(PlaybackPauseMessage(control_));
                }
            }
        });
    }

    ~KeyboardControlGuard()
    {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (terminal_changed_) {
            static_cast<void>(::tcsetattr(STDIN_FILENO, TCSANOW, &old_termios_));
        }
    }

private:
    PlayerControl& control_;
    std::atomic<bool> running_{false};
    bool terminal_changed_ = false;
    termios old_termios_{};
    std::thread thread_;
};

// The bag channels selected with --topics, renamed by --remap.
std::vector<BagChannelInfo> SelectPlaybackChannels(const BagInfo& info, const PlayCliOptions& options)
{
    std::vector<BagChannelInfo> outputChannels;
    const std::set<std::string> selectedTopics(options.topics.begin(), options.topics.end());
    for (auto channel : info.channels) {
        if (!selectedTopics.empty() && !selectedTopics.contains(channel.topic.topic)) {
            continue;
        }
        const auto remap = options.remaps.find(channel.topic.topic);
        if (remap != options.remaps.end()) {
            channel.topic.topic = remap->second;
        }
        outputChannels.emplace_back(std::move(channel));
    }
    return outputChannels;
}

std::map<std::string, std::string> CollectRuntimeRoutes(const PlaybackRouteMap& playbackRoutes)
{
    std::map<std::string, std::string> runtimeRoutes;
    for (const auto& [key, route] : playbackRoutes) {
        if (route.runtime_id) {
            runtimeRoutes.emplace(key, *route.runtime_id);
        }
    }
    return runtimeRoutes;
}

// The publisher Engine the Player owns for routes with configured drivers.
// Members are released in reverse order: publishers, Engine, config file.
struct PlayerOwnedPublishing {
    std::optional<TemporaryFileGuard> configGuard;
    std::unique_ptr<EngineGuard> engineGuard;
    std::unique_ptr<PlayerOwnedPublisherRegistry> publishers;
};

void StartPlayerOwnedPublishing(PlayerOwnedPublishing& publishing, const PlayCliOptions& options,
                                const std::vector<BagChannelInfo>& outputChannels,
                                const PlaybackRouteMap& playbackRoutes,
                                runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry)
{
    LoadPlayerTypeSupportPackages(options.config_file, typeSupportRegistry);
    const auto configPath = WritePlayerConfig(options.config_file, outputChannels, playbackRoutes, options.log_level);
    publishing.configGuard.emplace(configPath);
    auto engine = std::make_unique<runtime::core::Engine>();
    engine->Initialize({.cfg_file_path = configPath.string()});
    publishing.engineGuard = std::make_unique<EngineGuard>(std::move(engine));
    publishing.publishers = std::make_unique<PlayerOwnedPublisherRegistry>(
        publishing.engineGuard->Get().GetTransportBus(), typeSupportRegistry);
    for (const auto& channel : outputChannels) {
        const auto route = playbackRoutes.find(PlaybackTopicKey(channel.topic));
        if (route == playbackRoutes.end() || route->second.drivers.empty()) {
            continue;
        }
        publishing.publishers->Register(channel, route->second.drivers, route->second.configured_qos);
    }
    publishing.engineGuard->SetFuture(publishing.engineGuard->Get().AsyncStart());
    constexpr std::chrono::milliseconds playerStartSettleTime(200);
    std::this_thread::sleep_for(playerStartSettleTime);
}

bool PrintsPlaybackEvents(const PlayCliOptions& options)
{
    return options.log_level == "debug" || options.log_level == "info";
}

// Applies SIGUSR2 pause toggles and SIGINT/SIGTERM stops to `control`.
std::jthread StartPlaybackSignalMonitor(PlayerControl& control, const PlayCliOptions& options)
{
    return std::jthread([&control, &options](std::stop_token stopToken) {
        while (!stopToken.stop_requested() && !control.IsStopped()) {
            if (g_pause_toggle_requested.exchange(false)) {
                control.TogglePause();
                if (PrintsPlaybackEvents(options)) {
                    PrintPlaybackLine(PlaybackPauseMessage(control));
                }
            }
            if (g_stop_requested.load()) {
                control.Stop();
                break;
            }
            std::this_thread::sleep_for(STOP_POLL_INTERVAL);
        }
    });
}

BagPlayer::EventCallback MakePlaybackEventCallback(const PlayCliOptions& options)
{
    BagPlayer::EventCallback eventCallback;
    if (PrintsPlaybackEvents(options)) {
        eventCallback = [](std::string_view message) { PrintPlaybackLine(message); };
    }
    if (options.log_level == "debug") {
        std::ostringstream line;
        line << "Playback read-ahead queue: " << options.read_ahead_queue_size;
        line << ", selected topics: " << options.topics.size() << ", remaps: " << options.remaps.size();
        PrintPlaybackLine(line.str());
    }
    return eventCallback;
}

PlayerOptions MakePlayerOptions(const PlayCliOptions& options, std::map<std::string, std::string> runtimeRoutes,
                                std::filesystem::path runtimeRegistryPath)
{
    return PlayerOptions{.read_ahead_queue_size = options.read_ahead_queue_size,
                         .rate = options.rate,
                         .topics = options.topics,
                         .loop = options.loop,
                         .remaps = options.remaps,
                         .delay_seconds = options.delay_seconds,
                         .start_paused = options.start_paused,
                         .start_offset_seconds = options.start_offset_seconds,
                         .runtime_routes = std::move(runtimeRoutes),
                         .runtime_registry_path = std::move(runtimeRegistryPath)};
}

void PrintPlaybackStart(const BagInfo& info, const PlayCliOptions& options)
{
    std::ostringstream line;
    line << "Playing bag '" << info.bag_path.string() << "' at " << options.rate << "x.";
    PrintPlaybackLine(line.str());
    if (options.start_paused && (options.disable_keyboard_controls || ::isatty(STDIN_FILENO) == 0)) {
        PrintPlaybackLine("Playback starts paused: send SIGUSR2 to PID " + std::to_string(::getpid()) +
                          " to toggle pause.");
    }
}

void WaitForPlaybackAcknowledgments(const PlayCliOptions& options, const PlayerOwnedPublisherRegistry* publishers)
{
    if (options.wait_for_all_acked_seconds < 0.0) {
        return;
    }
    const auto timeout = std::chrono::milliseconds(static_cast<int64_t>(options.wait_for_all_acked_seconds * 1000.0));
    MW_ASSERT(publishers == nullptr || publishers->WaitForAcknowledgments(timeout),
              "Timed out waiting for Player publisher acknowledgments.");
}

bool HasDdsPlaybackRoute(const PlaybackRouteMap& playbackRoutes)
{
    return std::any_of(playbackRoutes.begin(), playbackRoutes.end(),
                       [](const auto& route) { return route.second.drivers.contains("dds"); });
}

// Plays the bag once configured; returns the number of published messages.
uint64_t PlayBag(const BagReader& reader, const PlayCliOptions& options, PlayerOptions playerOptions,
                 PlayerControl& control, PlayerOwnedPublisherRegistry* publisherRegistry,
                 runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry)
{
    BagPlayer::EventCallback eventCallback = MakePlaybackEventCallback(options);
    BagPlayer player(
        reader, std::move(playerOptions), control, std::move(eventCallback),
        [publisherRegistry](const TopicAdvertisement& advertisement) {
            return publisherRegistry != nullptr && publisherRegistry->Supports(advertisement);
        },
        [publisherRegistry](const TopicAdvertisement& advertisement,
                            const ibmw::transport::SerializedMessage& message) {
            MW_ASSERT(publisherRegistry != nullptr, "Player publisher registry is unavailable.");
            publisherRegistry->Publish(advertisement, message);
        },
        [&typeSupportRegistry](const BagChannelInfo& channel, const TopicAdvertisement& advertisement) {
            return CanTranscodePlayback(typeSupportRegistry, channel, advertisement);
        },
        [&typeSupportRegistry](const TopicAdvertisement& advertisement,
                               const ibmw::transport::SerializedMessage& message) {
            return TranscodePlaybackMessage(typeSupportRegistry, advertisement, message);
        });
    PrintPlaybackStart(reader.Info(), options);
    return player.Play();
}

int RunPlay(int argc, const char* const * argv)
{
    const auto options = ParsePlayOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }
    SimpleLoggerLevelGuard loggerLevel(options.log_level);
    auto reader =
        CreateBagReader(options.bag_path, ReaderOpenOptions{.expected_storage_id = options.storage_id,
                                                            .storage_config_file = options.storage_config_file});
    MW_ASSERT(options.start_offset_seconds * NS_PER_SECOND <= static_cast<double>(reader->Info().Duration()),
              "Playback start offset is outside the bag duration.");

    runtime::core::runtime_graph::TypeSupportRegistry playbackTypeSupportRegistry;
    const std::vector<BagChannelInfo> outputChannels = SelectPlaybackChannels(reader->Info(), options);
    auto playbackConfig = ResolvePlaybackConfig(options.config_file, outputChannels);
    const auto& playbackRoutes = playbackConfig.routes;
    const bool hasPlayerOwnedRoutes = std::any_of(playbackRoutes.begin(), playbackRoutes.end(),
                                                  [](const auto& route) { return !route.second.drivers.empty(); });
    std::map<std::string, std::string> runtimeRoutes = CollectRuntimeRoutes(playbackRoutes);
    MW_ASSERT(options.wait_for_all_acked_seconds < 0.0 || HasDdsPlaybackRoute(playbackRoutes),
              "--wait-for-all-acked requires a configured DDS playback route.");
    PlayerOwnedPublishing playerOwned;
    if (hasPlayerOwnedRoutes) {
        StartPlayerOwnedPublishing(playerOwned, options, outputChannels, playbackRoutes, playbackTypeSupportRegistry);
    }

    PlayerControl control(options.start_paused);
    g_stop_requested = false;
    g_pause_toggle_requested = false;
    SignalGuard signalGuard;
    KeyboardControlGuard keyboard(control, options.disable_keyboard_controls);
    std::jthread signalMonitor = StartPlaybackSignalMonitor(control, options);

    const uint64_t published =
        PlayBag(*reader, options,
                MakePlayerOptions(options, std::move(runtimeRoutes), std::move(playbackConfig.runtime_registry_path)),
                control, playerOwned.publishers.get(), playbackTypeSupportRegistry);
    WaitForPlaybackAcknowledgments(options, playerOwned.publishers.get());
    control.Stop();
    signalMonitor.request_stop();
    if (playerOwned.engineGuard) {
        playerOwned.engineGuard->Stop();
    }
    PrintPlaybackLine("Published " + std::to_string(published) + " message(s).");
    return 0;
}

bool TopicHasPublisher(const CaptureGraph& graph, std::string_view topic)
{
    const auto advertisements = graph.Find(topic);
    return std::any_of(advertisements.begin(), advertisements.end(),
                       [](const auto& advertisement) { return advertisement.published; });
}

// The selected topics that currently have a publisher, plus /clock for --use-sim-time.
std::set<std::string> CaptureTopicsFor(const CaptureGraph& graph, const std::set<std::string>& selectedTopics,
                                       bool useSimTime)
{
    std::set<std::string> result;
    for (const auto& topic : selectedTopics) {
        if (TopicHasPublisher(graph, topic)) {
            result.emplace(topic);
        }
    }
    if (useSimTime && TopicHasPublisher(graph, "/clock")) {
        result.emplace("/clock");
    }
    return result;
}

// Native capture still needs schemas for the actual envelope format.
// Only transcoding depends on serialization functions in the package.
void LoadTopicTypeSupport(const CaptureGraph& graph, runtime::core::runtime_graph::TypeSupportRegistry& registry,
                          const std::set<std::string>& topics)
{
    for (const auto& topic : topics) {
        for (const auto& endpoint : graph.Find(topic)) {
            if (endpoint.registry_advertisement && !endpoint.registry_advertisement->type_support_package.empty()) {
                registry.Load(endpoint.registry_advertisement->type_support_package);
            }
        }
    }
}

void RegisterUnpublishedChannels(const CaptureGraph& graph, RecorderCoordinator& coordinator,
                                 const std::set<std::string>& topics)
{
    for (const auto& topic : topics) {
        if (TopicHasPublisher(graph, topic)) {
            continue;
        }
        for (const auto& advertisement : graph.Find(topic)) {
            if (advertisement.published || advertisement.topic.serialization_type.empty()) {
                continue;
            }
            coordinator.RegisterChannel(StorageChannelDescriptor{.topic = advertisement.topic});
        }
    }
}

// The Engine and serialized capture operations of a network recording.
// Members are released in reverse order: Engine, logger, config file.
struct RecorderEngine {
    std::optional<TemporaryFileGuard> configGuard;
    ibmw::common::util::LoggerWrapper fallbackLogger;
    std::unique_ptr<EngineGuard> engineGuard;
    runtime::core::transport::SerializedTransportOperationsV2 operations;
};

void StartRecorderEngine(RecorderEngine& recorder, const RecordCliOptions& options, const RecordConnection& connection)
{
    const auto configPath = WriteRecorderConfig(connection, options.log_level);
    recorder.configGuard.emplace(configPath);
    auto engine = std::make_unique<runtime::core::Engine>();
    engine->Initialize({.cfg_file_path = configPath.string()});
    recorder.engineGuard = std::make_unique<EngineGuard>(std::move(engine));
    auto& bus = recorder.engineGuard->Get().GetTransportBus();
    for (const auto* driver : bus.GetUsedTransportDriver()) {
        if (driver->Name() != connection.driver) {
            continue;
        }
        const auto* capability = bus.GetSerializedTransportCapability(*driver);
        MW_ASSERT(capability && capability->HasValidContract() &&
                      capability->capture_mode == runtime::core::transport::SerializedCaptureMode::kNativeSerialized,
                  "Recorder driver '{}' does not provide native serialized capture.", connection.driver);
        recorder.operations = capability->operations;
    }
    MW_ASSERT(recorder.operations.context, "Recorder driver '{}' is unavailable.", connection.driver);
}

// The first Runtime Tap failure; any failure stops the recording.
struct RuntimeTapErrorState {
    std::mutex mutex;
    std::optional<std::string> error;
};

void RecordRuntimeTapError(RuntimeTapErrorState& state, const std::string& error)
{
    {
        std::lock_guard lock(state.mutex);
        if (!state.error) {
            state.error = error;
        }
    }
    g_stop_requested = true;
}

struct CaptureSourceContext {
    const runtime::core::transport::SerializedTransportOperationsV2& operations;
    const ibmw::common::util::LoggerWrapper& logger;
    runtime::core::topic_io::RegistrySubscriptionRuntime& registrySubscriptions;
    RecorderCoordinator*& runtimeTapCoordinator;
    RuntimeTapErrorState& runtimeTapErrors;
};

std::unique_ptr<SerializedMessageSource> CreateRuntimeTapCaptureSource(const CaptureEndpoint& endpoint,
                                                                       CaptureSourceContext& context)
{
    const auto& advertisement = *endpoint.registry_advertisement;
    MW_ASSERT(!advertisement.control_socket.empty(), "Registry topic '{}' has no Runtime Tap socket.",
              endpoint.topic.topic);
    RecorderCoordinator*& runtimeTapCoordinator = context.runtimeTapCoordinator;
    RuntimeTapErrorState& runtimeTapErrors = context.runtimeTapErrors;
    return std::make_unique<RuntimeTapSource>(
        advertisement,
        std::make_unique<UnixRuntimeTapClient>(
            advertisement.control_socket,
            [&runtimeTapCoordinator](uint64_t dropped) {
                if (runtimeTapCoordinator) {
                    runtimeTapCoordinator->AddDroppedMessages(dropped);
                }
            },
            [&runtimeTapErrors](const std::string& error) { RecordRuntimeTapError(runtimeTapErrors, error); },
            context.logger));
}

std::unique_ptr<SerializedMessageSource> CreateCaptureSource(const CaptureEndpoint& endpoint,
                                                             CaptureSourceContext& context)
{
    if (!endpoint.registry_advertisement) {
        MW_ASSERT(context.operations.supports_topic(context.operations.context, endpoint.topic),
                  "Driver '{}' does not support type '{}'.", endpoint.driver, endpoint.topic.msg_type);
        return std::make_unique<TransportSubscriptionSource>(
            endpoint.driver, context.operations,
            runtime::core::transport::SerializedSubscriberOptionsV2{.topic = endpoint.topic,
                                                                    .requested_qos = endpoint.topic.qos,
                                                                    .wire_topic_name = endpoint.wire_topic_name,
                                                                    .wire_type_name = endpoint.wire_type_name},
            context.logger);
    }
    if (endpoint.driver != "runtime-tap") {
        return context.registrySubscriptions.Create({*endpoint.registry_advertisement, endpoint.driver});
    }
    return CreateRuntimeTapCaptureSource(endpoint, context);
}

size_t ResolveCompressionThreads(size_t requested)
{
    return requested == 0 ? std::max<size_t>(1, std::thread::hardware_concurrency()) : requested;
}

RecorderCoordinator::Options MakeRecorderOptions(const RecordCliOptions& options)
{
    return RecorderCoordinator::Options{
        .storage = {.output_path = options.output,
                    .storage_id = options.storage_id,
                    .max_bag_size = options.max_bag_size,
                    .max_bag_duration_ns = static_cast<uint64_t>(options.max_bag_duration_seconds * NS_PER_SECOND),
                    .compression_mode = options.compression_mode,
                    .compression_format = options.compression_format,
                    .compression_queue_size = options.compression_queue_size,
                    .compression_threads = ResolveCompressionThreads(options.compression_threads),
                    .storage_preset_profile = options.storage_preset_profile,
                    .storage_config_file = options.storage_config_file},
        .queue = {.max_messages = 0,
                  .max_bytes = options.max_cache_size,
                  .full_policy = RecordQueue::FullPolicy::kDropNewest},
        .snapshot_mode = options.snapshot_mode};
}

// Pauses, completes, converts and time-stamps captured messages before they
// reach the coordinator. The first conversion failure stops the recording.
class RecordMessageAcceptor {
public:
    RecordMessageAcceptor(const RecordCliOptions& options,
                          runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry,
                          RecorderCoordinator& coordinator, bool recordClock)
        : options_(options),
          type_support_registry_(typeSupportRegistry),
          coordinator_(coordinator),
          recording_paused_(options.start_paused),
          record_clock_(recordClock)
    {}

    void Accept(ibmw::transport::SerializedMessage&& message)
    {
        if (recording_paused_.load()) {
            return;
        }
        if (message.topic.schema.schema_hash.empty() && !AttachSchema(message)) {
            return;
        }
        if (options_.serialization_format != "auto" &&
            message.topic.serialization_type != options_.serialization_format && !Convert(message)) {
            return;
        }
        if (options_.use_sim_time && !ApplySimTime(message)) {
            return;
        }
        if (coordinator_.Accept(std::move(message)) == RecordQueue::PushResult::kClosed) {
            g_stop_requested = true;
        }
    }

    // Returns true when recording is paused afterwards.
    bool TogglePause()
    {
        const bool paused = !recording_paused_.load();
        recording_paused_ = paused;
        return paused;
    }

    void SetRecordClock(bool recordClock) { record_clock_ = recordClock; }

    void ThrowIfFailed()
    {
        std::lock_guard lock(error_mutex_);
        MW_ASSERT(!error_, "{}", error_.value_or(""));
    }

private:
    void Fail(std::string error)
    {
        {
            std::lock_guard lock(error_mutex_);
            if (!error_) {
                error_ = std::move(error);
            }
        }
        g_stop_requested = true;
    }

    void FailConversion(const ibmw::transport::SerializedMessage& message, std::string_view reason)
    {
        Fail("Cannot transcode topic '" + message.topic.topic + "' type '" + message.topic.msg_type + "' from '" +
             message.topic.serialization_type + "' to '" + options_.serialization_format + "': " + std::string(reason));
    }

    bool AttachSchema(ibmw::transport::SerializedMessage& message)
    {
        const auto schema = type_support_registry_.FindSchema(message.topic.msg_type, message.topic.serialization_type);
        if (!schema) {
            Fail("No schema for received topic '" + message.topic.topic + "' type '" + message.topic.msg_type +
                 "' format '" + message.topic.serialization_type + "'.");
            return false;
        }
        message.topic.schema = *schema;
        return true;
    }

    bool Convert(ibmw::transport::SerializedMessage& message)
    {
        const auto typeSupport = type_support_registry_.Find(message.topic.msg_type);
        const auto targetSchema =
            type_support_registry_.FindSchema(message.topic.msg_type, options_.serialization_format);
        if (!typeSupport || !targetSchema ||
            !typeSupport.CheckSerializationTypeSupported(message.topic.serialization_type) ||
            !typeSupport.CheckSerializationTypeSupported(options_.serialization_format)) {
            FailConversion(message, "the loaded TypeSupport or target Schema is unavailable");
            return false;
        }
        auto object = typeSupport.CreateSharedPtr();
        if (!typeSupport.Deserialize(message.topic.serialization_type, *message.payload->NativeHandle(),
                                     object.get())) {
            FailConversion(message, "source deserialization failed");
            return false;
        }
        std::string converted = typeSupport.SimpleSerialize(options_.serialization_format, object.get());
        if (converted.empty()) {
            FailConversion(message, "target serialization failed");
            return false;
        }
        message.payload = MakeOwnedPayload(std::move(converted));
        message.topic.serialization_type = options_.serialization_format;
        message.topic.schema = *targetSchema;
        return true;
    }

    // A /clock sample advances the simulated time and is kept only when /clock is recorded.
    bool ApplyClock(ibmw::transport::SerializedMessage& message)
    {
        const auto timestamp = ExtractSimTime(message);
        if (!timestamp) {
            coordinator_.AddDroppedMessages();
            return false;
        }
        current_sim_time_ = *timestamp;
        sim_time_received_ = true;
        message.publish_timestamp = *timestamp;
        message.receive_timestamp = *timestamp;
        return record_clock_.load();
    }

    // Other messages wait for the first /clock sample and take the simulated time.
    bool ApplySimTime(ibmw::transport::SerializedMessage& message)
    {
        if (message.topic.topic == "/clock") {
            return ApplyClock(message);
        }
        if (!sim_time_received_.load()) {
            return false;
        }
        message.publish_timestamp = current_sim_time_.load();
        message.receive_timestamp = current_sim_time_.load();
        return true;
    }

    const RecordCliOptions& options_;
    runtime::core::runtime_graph::TypeSupportRegistry& type_support_registry_;
    RecorderCoordinator& coordinator_;
    std::atomic<bool> recording_paused_;
    std::atomic<bool> sim_time_received_{false};
    std::atomic<uint64_t> current_sim_time_{0};
    std::atomic<bool> record_clock_;
    std::mutex error_mutex_;
    std::optional<std::string> error_;
};

void PrintRecordingStart(const RecordCliOptions& options)
{
    std::cout << "Recording to '" << std::filesystem::absolute(options.output).string() << "' using ";
    std::cout << options.storage_id << " storage\n";
    if (options.snapshot_mode) {
        std::cout << "Snapshot mode: send SIGUSR1 to PID " << ::getpid() << " to flush the current snapshot.\n";
    }
    if (options.start_paused) {
        std::cout << "Recording starts paused: send SIGUSR2 to PID " << ::getpid() << " to toggle pause.\n";
    }
}

// SIGUSR2 toggles pause; SIGUSR1 flushes a snapshot in snapshot mode.
void HandleRecordSignals(const RecordCliOptions& options, RecorderCoordinator& coordinator,
                         RecordMessageAcceptor& acceptor)
{
    if (g_pause_toggle_requested.exchange(false)) {
        std::cout << (acceptor.TogglePause() ? "Recording paused.\n" : "Recording resumed.\n");
    }
    if (!g_snapshot_requested.exchange(false)) {
        return;
    }
    if (!options.snapshot_mode) {
        std::cout << "Ignoring SIGUSR1 because snapshot mode is disabled.\n";
        return;
    }
    // Bounded, so a stuck storage does not keep the loop from stopping.
    constexpr std::chrono::seconds snapshotTimeout(5);
    if (coordinator.TriggerSnapshot(snapshotTimeout)) {
        std::cout << "Snapshot completed.\n";
    } else {
        std::cout << "Snapshot is still being written.\n";
    }
}

// The discovered graph, the topics selected from it and the topics captured.
struct RecordTopics {
    CaptureGraph graph;
    std::set<std::string> selected;
    std::set<std::string> capture;
};

// The capture sources of a recording: transport subscriptions, registry
// subscriptions and Runtime Tap streams, created on demand by the planner.
struct RecordCapturePipeline {
    RecordCapturePipeline(RecordTopics& topics, RecorderEngine& recorder)
        : sourceContext{recorder.operations,
                        recorder.engineGuard ? recorder.engineGuard->Get().GetLogger() : recorder.fallbackLogger,
                        registrySubscriptions, runtimeTapCoordinator, runtimeTapErrors},
          planner(topics.graph, std::bind_front(&RecordCapturePipeline::CreateSource, this), registryAvailable)
    {}

    std::unique_ptr<SerializedMessageSource> CreateSource(const CaptureEndpoint& endpoint)
    {
        return CreateCaptureSource(endpoint, sourceContext);
    }

    RecorderCoordinator* runtimeTapCoordinator = nullptr;
    RuntimeTapErrorState runtimeTapErrors;
    runtime::core::topic_io::RegistrySubscriptionRuntime registrySubscriptions;
    const RegistrySubscriptionFilter registryAvailable = [this](const auto& subscription) {
        return registrySubscriptions.Available(subscription);
    };
    CaptureSourceContext sourceContext;
    BagCapturePlanner planner;
};

void SelectInitialTopics(RecordTopics& topics, RecordTopicSelector& selector, const RecordCliOptions& options,
                         runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry)
{
    topics.selected = selector.Select(topics.graph);
    ValidateCaptureSchemas(topics.graph, topics.selected);
    topics.capture = CaptureTopicsFor(topics.graph, topics.selected, options.use_sim_time);
    ValidateCaptureSchemas(topics.graph, topics.capture);
    LoadTopicTypeSupport(topics.graph, typeSupportRegistry, topics.capture);
}

// The state of a recording that follows the discovered topic graph.
struct RecordCaptureState {
    const RecordCliOptions& options;
    runtime::core::runtime_graph::TypeSupportRegistry& typeSupportRegistry;
    RecordDiscovery& discovery;
    RecordTopicSelector& selector;
    RecordTopics& topics;
    runtime::core::topic_io::RegistrySubscriptionRuntime& registrySubscriptions;
    const RegistrySubscriptionFilter& registryAvailable;
    const DynamicCaptureController::PlanBuilder& buildPlan;
};

// Queries the graph again and starts or stops capture for changed topics.
void RefreshCapture(RecordCaptureState& state, RecorderCoordinator& coordinator, RecordMessageAcceptor& acceptor,
                    DynamicCaptureController& controller)
{
    RecordTopics& topics = state.topics;
    topics.graph = state.discovery.Query();
    topics.selected = state.selector.Select(topics.graph);
    ValidateCaptureSchemas(topics.graph, topics.selected);
    RegisterUnpublishedChannels(topics.graph, coordinator, topics.selected);
    acceptor.SetRecordClock(topics.selected.contains("/clock"));
    topics.capture = CaptureTopicsFor(topics.graph, topics.selected, state.options.use_sim_time);
    ValidateCaptureSchemas(topics.graph, topics.capture);
    LoadTopicTypeSupport(topics.graph, state.typeSupportRegistry, topics.capture);
    controller.Reconcile(topics.capture, topics.graph, state.buildPlan, state.registryAvailable);
    state.registrySubscriptions.StartPending();
}

void RecordUntilStopped(RecordCaptureState& state, RecorderCoordinator& coordinator, RecordMessageAcceptor& acceptor,
                        DynamicCaptureController& controller)
{
    while (!g_stop_requested.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(state.options.polling_interval_ms));
        HandleRecordSignals(state.options, coordinator, acceptor);
        if (state.options.no_discovery) {
            continue;
        }
        RefreshCapture(state, coordinator, acceptor, controller);
    }
}

// Errors raised while the recording shuts down; the first one of each step is kept.
struct RecordStopErrors {
    std::exception_ptr source;
    std::exception_ptr coordinator;
    std::exception_ptr engine;
};

void StopCaptureSources(std::optional<DynamicCaptureController>& controller,
                        runtime::core::topic_io::RegistrySubscriptionRuntime& registrySubscriptions,
                        RecorderCoordinator*& runtimeTapCoordinator, RecordStopErrors& errors)
{
    try {
        controller->StopAll();
    } catch (...) {
        errors.source = std::current_exception();
    }
    runtimeTapCoordinator = nullptr;
    controller.reset();
    try {
        registrySubscriptions.Stop();
    } catch (...) {
        if (!errors.source) {
            errors.source = std::current_exception();
        }
    }
}

void CloseRecording(RecorderCoordinator& coordinator, EngineGuard* engineGuard, RecordStopErrors& errors)
{
    try {
        coordinator.Close();
    } catch (...) {
        errors.coordinator = std::current_exception();
    }
    if (engineGuard == nullptr) {
        return;
    }
    try {
        engineGuard->Stop();
    } catch (...) {
        errors.engine = std::current_exception();
    }
}

void ThrowRecordErrors(RecordMessageAcceptor& acceptor, RuntimeTapErrorState& runtimeTapErrors,
                       const RecordStopErrors& errors)
{
    acceptor.ThrowIfFailed();
    {
        std::lock_guard lock(runtimeTapErrors.mutex);
        MW_ASSERT(!runtimeTapErrors.error, "{}", runtimeTapErrors.error.value_or(""));
    }
    for (const auto& error : {errors.source, errors.coordinator, errors.engine}) {
        if (error) {
            std::rethrow_exception(error);
        }
    }
}

// Stops capture, closes the bag and the Engine, then reports the first failure.
void FinishRecording(std::optional<DynamicCaptureController>& controller, CaptureSourceContext& sourceContext,
                     RecorderCoordinator& coordinator, RecorderEngine& recorder, RecordMessageAcceptor& acceptor)
{
    RecordStopErrors stopErrors;
    StopCaptureSources(controller, sourceContext.registrySubscriptions, sourceContext.runtimeTapCoordinator,
                       stopErrors);
    CloseRecording(coordinator, recorder.engineGuard.get(), stopErrors);
    ThrowRecordErrors(acceptor, sourceContext.runtimeTapErrors, stopErrors);
}

void PrintRecordSummary(const RecorderCoordinator& coordinator)
{
    const auto& summary = coordinator.Summary();
    std::cout << "Recorded " << summary.message_count << " message(s) to '" << summary.output_path.string() << "'.\n";
    if (const auto conflicts = coordinator.SchemaConflictMessages(); conflicts != 0) {
        std::cerr << "Warning: dropped " << conflicts;
        std::cerr << " message(s) whose Schema conflicts with the one recorded for the same type.\n";
    }
}

RecordTopicSelector::Options MakeTopicSelection(const RecordCliOptions& options)
{
    return {.explicit_topics = options.topics,
            .all = options.all,
            .regex = options.regex,
            .exclude_regex = options.exclude_regex,
            .include_hidden_topics = options.include_hidden_topics,
            .include_unpublished_topics = options.include_unpublished_topics,
            .ignore_leaf_topics = options.ignore_leaf_topics};
}

void ResetRecordSignals()
{
    g_stop_requested = false;
    g_snapshot_requested = false;
    g_pause_toggle_requested = false;
}

void PrintCaptureEvent(std::string_view topic, std::string_view description, bool started)
{
    std::cout << "  " << (started ? "started " : "stopped ") << topic << " -> " << description << '\n';
}

void StartCoordinator(RecorderCoordinator& coordinator, RecordCapturePipeline& capture, const RecordTopics& topics)
{
    coordinator.Initialize();
    coordinator.Start();
    capture.runtimeTapCoordinator = &coordinator;
    RegisterUnpublishedChannels(topics.graph, coordinator, topics.selected);
}

void StartRecorderEngineLoop(RecorderEngine& recorder)
{
    if (recorder.engineGuard) {
        recorder.engineGuard->SetFuture(recorder.engineGuard->Get().AsyncStart());
    }
}

int RunRecord(int argc, const char* const * argv)
{
    auto options = ParseRecordOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }
    SimpleLoggerLevelGuard loggerLevel(options.log_level);
    runtime::core::runtime_graph::TypeSupportRegistry typeSupportRegistry;
    const auto connection = LoadRecordConnection(options.discovery, typeSupportRegistry);
    RecordDiscovery discovery(options.discovery, typeSupportRegistry);
    constexpr std::chrono::seconds initialDiscoveryTimeout(2);
    RecordTopics topics{.graph = discovery.Query(initialDiscoveryTimeout), .selected = {}, .capture = {}};
    RecordTopicSelector selector(MakeTopicSelection(options));
    SelectInitialTopics(topics, selector, options, typeSupportRegistry);
    RecorderEngine recorder;
    if (options.discovery.Network()) {
        StartRecorderEngine(recorder, options, connection);
    }
    RecordCapturePipeline capture(topics, recorder);

    RecorderCoordinator coordinator(MakeRecorderOptions(options), CreateStorage(options.storage_id));
    StartCoordinator(coordinator, capture, topics);
    PrintRecordingStart(options);

    ResetRecordSignals();
    SignalGuard signalGuard;
    RecordMessageAcceptor acceptor(options, typeSupportRegistry, coordinator, topics.selected.contains("/clock"));
    std::optional<DynamicCaptureController> controller;
    controller.emplace(
        [&acceptor](ibmw::transport::SerializedMessage&& message) { acceptor.Accept(std::move(message)); },
        PrintCaptureEvent);
    const DynamicCaptureController::PlanBuilder buildPlan = [&capture](std::string_view topic) {
        return capture.planner.BuildPlan(topic);
    };
    controller->Reconcile(topics.capture, topics.graph, buildPlan, capture.registryAvailable);
    capture.registrySubscriptions.StartPending();
    StartRecorderEngineLoop(recorder);
    RecordCaptureState state{options,
                             typeSupportRegistry,
                             discovery,
                             selector,
                             topics,
                             capture.registrySubscriptions,
                             capture.registryAvailable,
                             buildPlan};
    RecordUntilStopped(state, coordinator, acceptor, *controller);
    FinishRecording(controller, capture.sourceContext, coordinator, recorder, acceptor);
    PrintRecordSummary(coordinator);
    return 0;
}

} // namespace

} // namespace ibmw::extensions::record_playback_extension

extern "C" int IbmwRunBagCommand(int argc, const char* const * argv)
{
    using namespace ibmw::extensions::record_playback_extension;
    try {
        if (argc < MIN_BAG_ARGC || std::string_view(argv[1]) == "help" || std::string_view(argv[1]) == "--help" ||
            std::string_view(argv[1]) == "-h") {
            PrintBagUsage();
            return 0;
        }
        const std::string command = argv[1];
        if (command == "record") {
            return RunRecord(argc, argv);
        }
        if (command == "info") {
            return RunInfo(argc, argv);
        }
        if (command == "play") {
            return RunPlay(argc, argv);
        }
        if (command == "convert") {
            return RunConvert(argc, argv);
        }
        std::cerr << "Unknown ibmw bag command '" << command << "'.\n";
        return EXIT_USAGE_ERROR;
    } catch (const std::exception& error) {
        std::cerr << "ibmw bag failed: " << error.what() << '\n';
        return 1;
    }
}
