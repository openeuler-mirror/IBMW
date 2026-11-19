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

struct RecordCliOptions {
    std::vector<std::string> topics;
    std::filesystem::path output;
    bool help_requested = false;
    bool all = false;
    std::string regex;
    std::string exclude_regex;
    bool include_unpublished_topics = false;
    bool include_hidden_topics = false;
    bool ignore_leaf_topics = false;
    bool no_discovery = false;
    RecordDiscoveryOptions discovery;
    uint32_t polling_interval_ms = 100;
    std::string storage_id = "mcap";
    std::string serialization_format = "auto";
    uint64_t max_bag_size = 0;
    double max_bag_duration_seconds = 0.0;
    size_t max_cache_size = 100 * 1024 * 1024;
    std::string compression_mode = "none";
    std::string compression_format;
    size_t compression_queue_size = 1;
    size_t compression_threads = 1;
    bool snapshot_mode = false;
    std::string storage_preset_profile;
    std::filesystem::path storage_config_file;
    bool start_paused = false;
    bool use_sim_time = false;
    std::string log_level = "info";
};

void PrintBagUsage()
{
    std::cout << "Usage:\n"
                 "  ibmw bag record <topic> [<topic> ...] [options]\n"
                 "  ibmw bag record -a [options]\n"
                 "  ibmw bag info <bag_directory>\n"
                 "  ibmw bag play <bag_directory>\n"
                 "  ibmw bag convert <input_bag> -o <output_bag> [options]\n\n"
                 "Record selection:\n"
                 "  -a, --all                         Record all eligible topics\n"
                 "  -e, --regex <regex>               Include matching topics\n"
                 "  -x, --exclude <regex>             Exclude matching topics\n"
                 "  --include-hidden-topics           Include hidden topics\n"
                 "  --include-unpublished-topics      Include subscriber-only topics\n"
                 "  --ignore-leaf-topics              Ignore topics without publishers\n"
                 "  --no-discovery                    Use only the initial graph snapshot\n"
                 "  --registry                        Query local runtime registrations (default)\n"
                 "  --dds / --ros2 / --zenoh           Record topics from the selected network source\n"
                 "  --zenoh-domain <name>             Zenoh business domain\n"
                 "  --zenoh-config <path>             Optional separate discovery session config\n"
                 "  --domain <id>                     DDS/ROS2 domain (config or environment)\n"
                 "  --registry-path <path>            Local registration directory\n"
                 "  --config-file <path>              Recorder transport and TypeSupport\n"
                 "  -p, --polling-interval <ms>       Discovery polling period\n"
                 "  -o, --output <bag_directory>      Output directory\n"
                 "  -s, --storage <id>                mcap or sqlite3\n"
                 "  -f, --serialization-format <fmt>  auto/cdr/json/ros2\n"
                 "  -b, --max-bag-size <bytes>        Split size, zero disables\n"
                 "  -d, --max-bag-duration <seconds>  Split duration, zero disables\n"
                 "  --max-cache-size <bytes>          Bounded queue/cache size\n"
                 "  --compression-mode <mode>         none/file/message\n"
                 "  --compression-format <format>     zstd or lz4\n"
                 "  --compression-queue-size <count>  Compression queue limit\n"
                 "  --compression-threads <count>     Zero uses CPU count\n"
                 "  --snapshot-mode                   Buffer until SIGUSR1\n"
                 "  --storage-preset-profile <name>   Storage preset\n"
                 "  --storage-config-file <path>      Storage YAML configuration\n"
                 "  --start-paused                    Resume/pause with SIGUSR2\n"
                 "  --use-sim-time                    Gate on /clock timestamps\n"
                 "  --log-level <level>               debug/info/warn/error/fatal\n\n"
                 "Info:\n"
                 "  -s, --storage <id>                Require a storage plugin ID\n\n"
                 "Play:\n"
                 "  -s, --storage <id>                Require a storage plugin ID\n"
                 "  --read-ahead-queue-size <count>   Bounded prefetch queue\n"
                 "  -r, --rate <factor>               Playback rate greater than zero\n"
                 "  --topics <topic> [<topic> ...]    Play selected topics\n"
                 "  -l, --loop                        Repeat playback until stopped\n"
                 "  -m, --remap <from:=to>            Remap a topic\n"
                 "  -d, --delay <seconds>             Delay before each playback loop\n"
                 "  --disable-keyboard-controls       Disable space pause/resume\n"
                 "  -p, --start-paused                Start in paused state\n"
                 "  --start-offset <seconds>          Skip from the bag start\n"
                 "  --config-file <path>              Required playback transport configuration\n"
                 "  --storage-config-file <path>      Reader configuration YAML\n"
                 "  --wait-for-all-acked <seconds>    Wait for reliable acknowledgments\n"
                 "  --log-level <level>               debug/info/warn/error/fatal\n\n"
                 "Convert:\n"
                 "  -i, --input <bag>                 Input bag (or positional)\n"
                 "  -o, --output <bag_directory>      Output bag directory\n"
                 "  --input-format <format>           auto, ibmw, or rosbag2\n"
                 "  --output-format <format>          ibmw or rosbag2\n"
                 "  -s, --storage <id>                Output storage: mcap or sqlite3\n"
                 "  --input-storage <id>              Require input storage plugin ID\n"
                 "  -b, --max-bag-size <bytes>        Output split size, zero disables\n"
                 "  -d, --max-bag-duration <seconds>  Output split duration\n"
                 "  --compression-mode <mode>         none/file/message (MCAP only)\n"
                 "  --compression-format <format>     zstd or lz4\n"
                 "  --compression-queue-size <count>  Compression queue limit\n"
                 "  --compression-threads <count>     Zero uses CPU count\n"
                 "  --storage-preset-profile <name>   Output storage preset\n"
                 "  --input-storage-config-file <p>   Reader configuration YAML\n"
                 "  --storage-config-file <path>      Writer configuration YAML\n";
}

struct InfoCliOptions {
    std::filesystem::path bag_path;
    std::string storage_id;
    bool help_requested = false;
};

struct PlayCliOptions {
    std::filesystem::path bag_path;
    std::string storage_id;
    size_t read_ahead_queue_size = 1000;
    double rate = 1.0;
    std::vector<std::string> topics;
    bool loop = false;
    std::map<std::string, std::string> remaps;
    double delay_seconds = 0.0;
    bool disable_keyboard_controls = false;
    bool start_paused = false;
    double start_offset_seconds = 0.0;
    std::string log_level = "info";
    std::filesystem::path config_file;
    std::filesystem::path storage_config_file;
    double wait_for_all_acked_seconds = -1.0;
    bool help_requested = false;
};

struct ConvertCliOptions {
    std::filesystem::path input;
    std::filesystem::path output;
    std::string input_format = "auto";
    std::string output_format = "ibmw";
    std::string input_storage_id;
    std::string storage_id = "mcap";
    uint64_t max_bag_size = 0;
    double max_bag_duration_seconds = 0.0;
    std::string compression_mode = "none";
    std::string compression_format;
    size_t compression_queue_size = 1;
    size_t compression_threads = 1;
    std::string storage_preset_profile;
    std::filesystem::path input_storage_config_file;
    std::filesystem::path storage_config_file;
    bool help_requested = false;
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

std::filesystem::path DefaultOutputPath()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm localTime{};
    if (localtime_r(&time, &localTime) == nullptr) {
        return "ibmwbag"; // the clock cannot be converted: name without a timestamp
    }
    std::ostringstream name;
    name << "ibmwbag_" << std::put_time(&localTime, "%Y%m%d_%H%M%S");
    return name.str();
}

// The whole value must parse: no sign, whitespace or trailing text, and no
// out-of-range value (std::stoull wraps "-1" and accepts "10abc").
template <typename T>
T ParseUnsigned(std::string_view value, std::string_view option)
{
    T result{};
    const char* end = value.data() + value.size();
    const auto [ptr, ec] = std::from_chars(value.data(), end, result);
    MW_ASSERT(ec == std::errc() && ptr == end, "{} requires a valid non-negative integer.", option);
    return result;
}

size_t ParseSize(std::string_view value, std::string_view option)
{
    return ParseUnsigned<size_t>(value, option);
}

double ParseDouble(std::string_view value, std::string_view option)
{
    double result = 0;
    const char* end = value.data() + value.size();
    const auto [ptr, ec] = std::from_chars(value.data(), end, result);
    MW_ASSERT(ec == std::errc() && ptr == end && std::isfinite(result), "{} requires a numeric value.", option);
    return result;
}

RecordCliOptions ParseRecordOptions(int argc, const char* const* argv)
{
    RecordCliOptions options;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index];
        if (options.discovery.ParseArgument(index, argc, argv)) {
            continue;
        }
        if (argument == "-o" || argument == "--output") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.output = argv[++index];
        } else if (argument.starts_with("--output=")) {
            options.output = argument.substr(std::string("--output=").size());
        } else if (argument == "-a" || argument == "--all") {
            options.all = true;
        } else if (argument == "-e" || argument == "--regex") {
            MW_ASSERT(index + 1 < argc, "{} requires a regular expression.", argument);
            options.regex = argv[++index];
        } else if (argument.starts_with("--regex=")) {
            options.regex = argument.substr(std::string("--regex=").size());
        } else if (argument == "-x" || argument == "--exclude") {
            MW_ASSERT(index + 1 < argc, "{} requires a regular expression.", argument);
            options.exclude_regex = argv[++index];
        } else if (argument.starts_with("--exclude=")) {
            options.exclude_regex = argument.substr(std::string("--exclude=").size());
        } else if (argument == "--include-unpublished-topics") {
            options.include_unpublished_topics = true;
        } else if (argument == "--include-hidden-topics") {
            options.include_hidden_topics = true;
        } else if (argument == "--ignore-leaf-topics") {
            options.ignore_leaf_topics = true;
        } else if (argument == "--no-discovery") {
            options.no_discovery = true;
        } else if (argument == "-p" || argument == "--polling-interval") {
            MW_ASSERT(index + 1 < argc, "{} requires milliseconds.", argument);
            options.polling_interval_ms = ParseUnsigned<uint32_t>(argv[++index], argument);
        } else if (argument.starts_with("--polling-interval=")) {
            options.polling_interval_ms =
                ParseUnsigned<uint32_t>(argument.substr(std::string("--polling-interval=").size()), argument);
        } else if (argument == "-s" || argument == "--storage") {
            MW_ASSERT(index + 1 < argc, "{} requires a storage ID.", argument);
            options.storage_id = argv[++index];
        } else if (argument.starts_with("--storage=")) {
            options.storage_id = argument.substr(std::string("--storage=").size());
        } else if (argument == "-f" || argument == "--serialization-format") {
            MW_ASSERT(index + 1 < argc, "{} requires a format.", argument);
            options.serialization_format = argv[++index];
        } else if (argument.starts_with("--serialization-format=")) {
            options.serialization_format = argument.substr(std::string("--serialization-format=").size());
        } else if (argument == "-b" || argument == "--max-bag-size") {
            MW_ASSERT(index + 1 < argc, "{} requires bytes.", argument);
            options.max_bag_size = ParseUnsigned<uint64_t>(argv[++index], argument);
        } else if (argument.starts_with("--max-bag-size=")) {
            options.max_bag_size =
                ParseUnsigned<uint64_t>(argument.substr(std::string("--max-bag-size=").size()), argument);
        } else if (argument == "-d" || argument == "--max-bag-duration") {
            MW_ASSERT(index + 1 < argc, "{} requires seconds.", argument);
            options.max_bag_duration_seconds = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--max-bag-duration=")) {
            options.max_bag_duration_seconds =
                ParseDouble(argument.substr(std::string("--max-bag-duration=").size()), argument);
        } else if (argument == "--max-cache-size") {
            MW_ASSERT(index + 1 < argc, "{} requires bytes.", argument);
            options.max_cache_size = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--max-cache-size=")) {
            options.max_cache_size = ParseSize(argument.substr(std::string("--max-cache-size=").size()), argument);
        } else if (argument == "--compression-mode") {
            MW_ASSERT(index + 1 < argc, "{} requires a mode.", argument);
            options.compression_mode = argv[++index];
        } else if (argument.starts_with("--compression-mode=")) {
            options.compression_mode = argument.substr(std::string("--compression-mode=").size());
        } else if (argument == "--compression-format") {
            MW_ASSERT(index + 1 < argc, "{} requires a format.", argument);
            options.compression_format = argv[++index];
        } else if (argument.starts_with("--compression-format=")) {
            options.compression_format = argument.substr(std::string("--compression-format=").size());
        } else if (argument == "--compression-queue-size") {
            MW_ASSERT(index + 1 < argc, "{} requires a count.", argument);
            options.compression_queue_size = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--compression-queue-size=")) {
            options.compression_queue_size =
                ParseSize(argument.substr(std::string("--compression-queue-size=").size()), argument);
        } else if (argument == "--compression-threads") {
            MW_ASSERT(index + 1 < argc, "{} requires a count.", argument);
            options.compression_threads = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--compression-threads=")) {
            options.compression_threads =
                ParseSize(argument.substr(std::string("--compression-threads=").size()), argument);
        } else if (argument == "--snapshot-mode") {
            options.snapshot_mode = true;
        } else if (argument == "--storage-preset-profile") {
            MW_ASSERT(index + 1 < argc, "{} requires a profile.", argument);
            options.storage_preset_profile = argv[++index];
        } else if (argument.starts_with("--storage-preset-profile=")) {
            options.storage_preset_profile = argument.substr(std::string("--storage-preset-profile=").size());
        } else if (argument == "--storage-config-file") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.storage_config_file = argv[++index];
        } else if (argument.starts_with("--storage-config-file=")) {
            options.storage_config_file = argument.substr(std::string("--storage-config-file=").size());
        } else if (argument == "--start-paused") {
            options.start_paused = true;
        } else if (argument == "--use-sim-time") {
            options.use_sim_time = true;
        } else if (argument == "--log-level") {
            MW_ASSERT(index + 1 < argc, "{} requires a level.", argument);
            options.log_level = argv[++index];
        } else if (argument.starts_with("--log-level=")) {
            options.log_level = argument.substr(std::string("--log-level=").size());
        } else if (argument == "-h" || argument == "--help") {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        } else if (!argument.empty() && argument.front() == '-') {
            MW_ASSERT(false, "Unsupported bag record option '{}'.", argument);
        } else {
            options.topics.emplace_back(argument);
        }
    }
    MW_ASSERT(!options.topics.empty() || options.all || !options.regex.empty(),
              "bag record requires topics, --all, or --regex.");
    options.discovery.Validate();
    MW_ASSERT(options.discovery.source.backend != ibmw::discovery::DiscoveryBackend::kDds || !options.use_sim_time,
              "--use-sim-time requires logical /clock names; raw DDS recording does not remap topics.");
    MW_ASSERT(options.polling_interval_ms > 0, "Polling interval must be greater than zero.");
    MW_ASSERT(options.storage_id == "mcap" || options.storage_id == "sqlite3", "Storage must be mcap or sqlite3.");
    MW_ASSERT(!options.serialization_format.empty(), "Serialization format cannot be empty.");
    MW_ASSERT(options.max_bag_duration_seconds >= 0.0, "Max bag duration cannot be negative.");
    MW_ASSERT(options.compression_mode == "none" || options.compression_mode == "file" ||
                  options.compression_mode == "message",
              "Unsupported compression mode '{}'.", options.compression_mode);
    MW_ASSERT(options.compression_mode == "none" || options.compression_format == "zstd" ||
                  options.compression_format == "lz4",
              "Compression mode requires zstd or lz4 format.");
    MW_ASSERT(options.storage_id == "mcap" || options.compression_mode == "none",
              "Compression is only supported by MCAP storage.");
    MW_ASSERT(options.compression_queue_size > 0, "Compression queue size must be greater than zero.");
    MW_ASSERT(options.max_cache_size > 0,
              "Max cache size must be greater than zero; synchronous recording is "
              "unsupported.");
    static const std::set<std::string> logLevels{"debug", "info", "warn", "error", "fatal"};
    MW_ASSERT(logLevels.contains(options.log_level), "Invalid log level.");
    MW_ASSERT(options.storage_config_file.empty() || std::filesystem::is_regular_file(options.storage_config_file),
              "Storage config file does not exist.");
    if (options.output.empty()) {
        options.output = DefaultOutputPath();
    }
    return options;
}

InfoCliOptions ParseInfoOptions(int argc, const char* const* argv)
{
    InfoCliOptions options;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-s" || argument == "--storage") {
            MW_ASSERT(index + 1 < argc, "{} requires a storage ID.", argument);
            options.storage_id = argv[++index];
        } else if (argument.starts_with("--storage=")) {
            options.storage_id = argument.substr(std::string("--storage=").size());
        } else if (argument == "-h" || argument == "--help") {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        } else if (!argument.empty() && argument.front() == '-') {
            MW_ASSERT(false, "Unsupported bag info option '{}'.", argument);
        } else {
            MW_ASSERT(options.bag_path.empty(), "bag info accepts one bag path.");
            options.bag_path = argument;
        }
    }
    MW_ASSERT(!options.bag_path.empty(), "bag info requires a bag path.");
    return options;
}

void ParseRemap(std::string_view value, PlayCliOptions& options)
{
    constexpr std::string_view remapSeparator = ":=";
    const auto separator = value.find(remapSeparator);
    MW_ASSERT(separator != std::string_view::npos && separator != 0 && separator + remapSeparator.size() < value.size(),
              "Remap '{}' must use from:=to syntax.", value);
    const std::string from(value.substr(0, separator));
    const std::string to(value.substr(separator + remapSeparator.size()));
    MW_ASSERT(options.remaps.emplace(from, to).second, "Topic '{}' is remapped more than once.", from);
}

PlayCliOptions ParsePlayOptions(int argc, const char* const* argv)
{
    PlayCliOptions options;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-s" || argument == "--storage") {
            MW_ASSERT(index + 1 < argc, "{} requires a storage ID.", argument);
            options.storage_id = argv[++index];
        } else if (argument.starts_with("--storage=")) {
            options.storage_id = argument.substr(std::string("--storage=").size());
        } else if (argument == "--read-ahead-queue-size") {
            MW_ASSERT(index + 1 < argc, "{} requires a count.", argument);
            options.read_ahead_queue_size = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--read-ahead-queue-size=")) {
            options.read_ahead_queue_size =
                ParseSize(argument.substr(std::string("--read-ahead-queue-size=").size()), "--read-ahead-queue-size");
        } else if (argument == "-r" || argument == "--rate") {
            MW_ASSERT(index + 1 < argc, "{} requires a factor.", argument);
            options.rate = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--rate=")) {
            options.rate = ParseDouble(argument.substr(std::string("--rate=").size()), "--rate");
        } else if (argument == "--topics") {
            MW_ASSERT(!options.bag_path.empty(), "Place the bag path before --topics.");
            const size_t previousSize = options.topics.size();
            while (index + 1 < argc && argv[index + 1][0] != '-') {
                options.topics.emplace_back(argv[++index]);
            }
            MW_ASSERT(options.topics.size() != previousSize, "--topics requires at least one topic.");
        } else if (argument == "-l" || argument == "--loop") {
            options.loop = true;
        } else if (argument == "-m" || argument == "--remap") {
            MW_ASSERT(index + 1 < argc, "{} requires from:=to.", argument);
            ParseRemap(argv[++index], options);
        } else if (argument.starts_with("--remap=")) {
            ParseRemap(argument.substr(std::string("--remap=").size()), options);
        } else if (argument == "-d" || argument == "--delay") {
            MW_ASSERT(index + 1 < argc, "{} requires seconds.", argument);
            options.delay_seconds = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--delay=")) {
            options.delay_seconds = ParseDouble(argument.substr(std::string("--delay=").size()), "--delay");
        } else if (argument == "--disable-keyboard-controls") {
            options.disable_keyboard_controls = true;
        } else if (argument == "-p" || argument == "--start-paused") {
            options.start_paused = true;
        } else if (argument == "--start-offset") {
            MW_ASSERT(index + 1 < argc, "{} requires seconds.", argument);
            options.start_offset_seconds = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--start-offset=")) {
            options.start_offset_seconds =
                ParseDouble(argument.substr(std::string("--start-offset=").size()), "--start-offset");
        } else if (argument == "--config-file") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.config_file = argv[++index];
        } else if (argument.starts_with("--config-file=")) {
            options.config_file = argument.substr(std::string("--config-file=").size());
        } else if (argument == "--storage-config-file") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.storage_config_file = argv[++index];
        } else if (argument.starts_with("--storage-config-file=")) {
            options.storage_config_file = argument.substr(std::string("--storage-config-file=").size());
        } else if (argument == "--wait-for-all-acked") {
            MW_ASSERT(index + 1 < argc, "{} requires seconds.", argument);
            options.wait_for_all_acked_seconds = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--wait-for-all-acked=")) {
            options.wait_for_all_acked_seconds =
                ParseDouble(argument.substr(std::string("--wait-for-all-acked=").size()), "--wait-for-all-acked");
        } else if (argument == "--log-level") {
            MW_ASSERT(index + 1 < argc, "{} requires a level.", argument);
            options.log_level = argv[++index];
        } else if (argument.starts_with("--log-level=")) {
            options.log_level = argument.substr(std::string("--log-level=").size());
        } else if (argument == "-h" || argument == "--help") {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        } else if (!argument.empty() && argument.front() == '-') {
            MW_ASSERT(false, "Unsupported bag play option '{}'.", argument);
        } else {
            MW_ASSERT(options.bag_path.empty(), "bag play accepts one bag path.");
            options.bag_path = argument;
        }
    }
    MW_ASSERT(!options.bag_path.empty(), "bag play requires a bag path.");
    MW_ASSERT(options.read_ahead_queue_size > 0, "Read-ahead queue cannot be zero.");
    MW_ASSERT(options.rate > 0.0, "Playback rate must be greater than zero.");
    MW_ASSERT(options.delay_seconds >= 0.0, "Playback delay cannot be negative.");
    MW_ASSERT(options.start_offset_seconds >= 0.0, "Playback start offset cannot be negative.");
    MW_ASSERT(options.wait_for_all_acked_seconds >= -1.0, "Acknowledgment timeout cannot be less than -1.");
    static const std::set<std::string> logLevels{"debug", "info", "warn", "error", "fatal"};
    MW_ASSERT(logLevels.contains(options.log_level), "Unsupported log level '{}'.", options.log_level);
    MW_ASSERT(!options.config_file.empty(), "bag play requires --config-file.");
    MW_ASSERT(std::filesystem::is_regular_file(options.config_file), "Player config file does not exist.");
    MW_ASSERT(options.storage_config_file.empty() || std::filesystem::is_regular_file(options.storage_config_file),
              "Storage config file does not exist.");
    return options;
}

ConvertCliOptions ParseConvertOptions(int argc, const char* const* argv)
{
    ConvertCliOptions options;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-i" || argument == "--input") {
            MW_ASSERT(index + 1 < argc, "{} requires a bag path.", argument);
            MW_ASSERT(options.input.empty(), "bag convert accepts one input bag.");
            options.input = argv[++index];
        } else if (argument.starts_with("--input=")) {
            MW_ASSERT(options.input.empty(), "bag convert accepts one input bag.");
            options.input = argument.substr(std::string("--input=").size());
        } else if (argument == "-o" || argument == "--output") {
            MW_ASSERT(index + 1 < argc, "{} requires a bag path.", argument);
            MW_ASSERT(options.output.empty(), "bag convert accepts one output bag.");
            options.output = argv[++index];
        } else if (argument.starts_with("--output=")) {
            MW_ASSERT(options.output.empty(), "bag convert accepts one output bag.");
            options.output = argument.substr(std::string("--output=").size());
        } else if (argument == "--input-format") {
            MW_ASSERT(index + 1 < argc, "{} requires a format.", argument);
            options.input_format = argv[++index];
        } else if (argument.starts_with("--input-format=")) {
            options.input_format = argument.substr(std::string("--input-format=").size());
        } else if (argument == "--output-format") {
            MW_ASSERT(index + 1 < argc, "{} requires a format.", argument);
            options.output_format = argv[++index];
        } else if (argument.starts_with("--output-format=")) {
            options.output_format = argument.substr(std::string("--output-format=").size());
        } else if (argument == "-s" || argument == "--storage") {
            MW_ASSERT(index + 1 < argc, "{} requires a storage ID.", argument);
            options.storage_id = argv[++index];
        } else if (argument.starts_with("--storage=")) {
            options.storage_id = argument.substr(std::string("--storage=").size());
        } else if (argument == "--input-storage") {
            MW_ASSERT(index + 1 < argc, "{} requires a storage ID.", argument);
            options.input_storage_id = argv[++index];
        } else if (argument.starts_with("--input-storage=")) {
            options.input_storage_id = argument.substr(std::string("--input-storage=").size());
        } else if (argument == "-b" || argument == "--max-bag-size") {
            MW_ASSERT(index + 1 < argc, "{} requires bytes.", argument);
            options.max_bag_size = ParseUnsigned<uint64_t>(argv[++index], argument);
        } else if (argument.starts_with("--max-bag-size=")) {
            options.max_bag_size =
                ParseUnsigned<uint64_t>(argument.substr(std::string("--max-bag-size=").size()), argument);
        } else if (argument == "-d" || argument == "--max-bag-duration") {
            MW_ASSERT(index + 1 < argc, "{} requires seconds.", argument);
            options.max_bag_duration_seconds = ParseDouble(argv[++index], argument);
        } else if (argument.starts_with("--max-bag-duration=")) {
            options.max_bag_duration_seconds =
                ParseDouble(argument.substr(std::string("--max-bag-duration=").size()), "--max-bag-duration");
        } else if (argument == "--compression-mode") {
            MW_ASSERT(index + 1 < argc, "{} requires a mode.", argument);
            options.compression_mode = argv[++index];
        } else if (argument.starts_with("--compression-mode=")) {
            options.compression_mode = argument.substr(std::string("--compression-mode=").size());
        } else if (argument == "--compression-format") {
            MW_ASSERT(index + 1 < argc, "{} requires a format.", argument);
            options.compression_format = argv[++index];
        } else if (argument.starts_with("--compression-format=")) {
            options.compression_format = argument.substr(std::string("--compression-format=").size());
        } else if (argument == "--compression-queue-size") {
            MW_ASSERT(index + 1 < argc, "{} requires a count.", argument);
            options.compression_queue_size = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--compression-queue-size=")) {
            options.compression_queue_size =
                ParseSize(argument.substr(std::string("--compression-queue-size=").size()), "--compression-queue-size");
        } else if (argument == "--compression-threads") {
            MW_ASSERT(index + 1 < argc, "{} requires a count.", argument);
            options.compression_threads = ParseSize(argv[++index], argument);
        } else if (argument.starts_with("--compression-threads=")) {
            options.compression_threads =
                ParseSize(argument.substr(std::string("--compression-threads=").size()), "--compression-threads");
        } else if (argument == "--storage-preset-profile") {
            MW_ASSERT(index + 1 < argc, "{} requires a profile.", argument);
            options.storage_preset_profile = argv[++index];
        } else if (argument.starts_with("--storage-preset-profile=")) {
            options.storage_preset_profile = argument.substr(std::string("--storage-preset-profile=").size());
        } else if (argument == "--input-storage-config-file") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.input_storage_config_file = argv[++index];
        } else if (argument.starts_with("--input-storage-config-file=")) {
            options.input_storage_config_file = argument.substr(std::string("--input-storage-config-file=").size());
        } else if (argument == "--storage-config-file") {
            MW_ASSERT(index + 1 < argc, "{} requires a path.", argument);
            options.storage_config_file = argv[++index];
        } else if (argument.starts_with("--storage-config-file=")) {
            options.storage_config_file = argument.substr(std::string("--storage-config-file=").size());
        } else if (argument == "-h" || argument == "--help") {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        } else if (!argument.empty() && argument.front() == '-') {
            MW_ASSERT(false, "Unsupported bag convert option '{}'.", argument);
        } else {
            MW_ASSERT(options.input.empty(), "bag convert accepts one input bag.");
            options.input = argument;
        }
    }

    MW_ASSERT(!options.input.empty(), "bag convert requires an input bag.");
    MW_ASSERT(!options.output.empty(), "bag convert requires --output.");
    MW_ASSERT(options.storage_id == "mcap" || options.storage_id == "sqlite3",
              "Output storage must be mcap or sqlite3.");
    MW_ASSERT(options.input_format == "auto" || options.input_format == "ibmw" || options.input_format == "rosbag2",
              "Input format must be auto, ibmw, or rosbag2.");
    MW_ASSERT(options.output_format == "ibmw" || options.output_format == "rosbag2",
              "Output format must be ibmw or rosbag2.");
    MW_ASSERT(
        options.input_storage_id.empty() || options.input_storage_id == "mcap" || options.input_storage_id == "sqlite3",
        "Input storage must be mcap or sqlite3.");
    MW_ASSERT(options.max_bag_duration_seconds >= 0.0, "Max bag duration cannot be negative.");
    MW_ASSERT(options.compression_mode == "none" || options.compression_mode == "file" ||
                  options.compression_mode == "message",
              "Unsupported compression mode '{}'.", options.compression_mode);
    MW_ASSERT(options.compression_mode == "none" || options.storage_id == "mcap",
              "Compression is only supported for MCAP output.");
    MW_ASSERT(options.compression_mode == "none" || options.compression_format == "zstd" ||
                  options.compression_format == "lz4",
              "Compression requires zstd or lz4.");
    MW_ASSERT(options.compression_mode != "none" || options.compression_format.empty(),
              "Compression format requires a compression mode.");
    MW_ASSERT(options.compression_mode == "none" || options.compression_queue_size > 0,
              "Compression queue size cannot be zero.");
    MW_ASSERT(options.input_storage_config_file.empty() ||
                  std::filesystem::is_regular_file(options.input_storage_config_file),
              "Input storage config file does not exist.");
    MW_ASSERT(options.storage_config_file.empty() || std::filesystem::is_regular_file(options.storage_config_file),
              "Output storage config file does not exist.");
    return options;
}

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

ResolvedPlaybackConfig ResolvePlaybackConfig(const std::filesystem::path& configPath,
                                             const std::vector<BagChannelInfo>& channels)
{
    ResolvedPlaybackConfig result;
    const YAML::Node root = YAML::LoadFile(configPath.string());
    MW_ASSERT(root.IsMap() && root["ibmw"] && root["ibmw"].IsMap(), "Player config must contain an 'ibmw' map.");
    const YAML::Node ibmw = root["ibmw"];
    const YAML::Node messaging = ibmw["messaging"];
    MW_ASSERT(!messaging.IsDefined() || messaging.IsNull() || messaging.IsMap(), "ibmw.messaging must be a map.");
    const bool hasMessaging = messaging.IsDefined() && !messaging.IsNull();
    const YAML::Node publishers = hasMessaging ? messaging["publishers"] : YAML::Node{};
    const YAML::Node bagPlayback = ibmw["bag_playback"];
    MW_ASSERT(!bagPlayback.IsDefined() || bagPlayback.IsNull() || bagPlayback.IsMap(),
              "ibmw.bag_playback must be a map.");
    const YAML::Node runtimeRoutes =
        bagPlayback.IsDefined() && !bagPlayback.IsNull() ? bagPlayback["runtime_routes"] : YAML::Node{};
    const YAML::Node runtimeGraph = ibmw["runtime_graph"];
    MW_ASSERT(!runtimeGraph.IsDefined() || runtimeGraph.IsNull() || runtimeGraph.IsMap(),
              "ibmw.runtime_graph must be a map.");
    if (runtimeGraph.IsDefined() && !runtimeGraph.IsNull() && runtimeGraph["registry_path"].IsDefined() &&
        !runtimeGraph["registry_path"].IsNull()) {
        result.runtime_registry_path = runtimeGraph["registry_path"].as<std::string>();
        MW_ASSERT(!result.runtime_registry_path.empty(), "ibmw.runtime_graph.registry_path cannot be empty.");
    } else if (bagPlayback.IsDefined() && !bagPlayback.IsNull() && bagPlayback["runtime_registry_path"].IsDefined() &&
               !bagPlayback["runtime_registry_path"].IsNull()) {
        result.runtime_registry_path = bagPlayback["runtime_registry_path"].as<std::string>();
        MW_ASSERT(!result.runtime_registry_path.empty(), "ibmw.bag_playback.runtime_registry_path cannot be empty.");
    }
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
    if (ibmw["extensions"] && ibmw["extensions"]["items"]) {
        for (auto extension : ibmw["extensions"]["items"]) {
            if (!extension["path"]) {
                continue;
            }
            std::filesystem::path path = extension["path"].as<std::string>();
            if (path.is_relative() && path.has_parent_path()) {
                extension["path"] =
                    std::filesystem::absolute(sourcePath.parent_path() / path).lexically_normal().string();
            }
        }
    }
    std::transform(logLevel.begin(), logLevel.end(), logLevel.begin(),
                   [](unsigned char value) { return static_cast<char>(std::toupper(value)); });
    ibmw["logging"]["core_level"] = logLevel;

    YAML::Node messaging = YAML::Clone(sourceIbmw["messaging"]);
    messaging.remove("subscribers");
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

    if (!ros2Topics.empty() && messaging["drivers"] && messaging["drivers"].IsSequence()) {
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

        for (const auto& driver : requestedDrivers) {
            if (driver != "dds") {
                entry.bus_publish = true;
            }
        }
        if (entry.bus_publish) {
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

int RunInfo(int argc, const char* const* argv)
{
    const auto options = ParseInfoOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }
    auto reader = CreateBagReader(options.bag_path, ReaderOpenOptions{.expected_storage_id = options.storage_id});
    const auto& info = reader->Info();

    std::cout << "Files:             " << info.files.size() << '\n'
              << "Bag size:          " << info.total_size << " B\n"
              << "Storage id:        " << info.storage_id << '\n'
              << "Bag version:       " << info.version << '\n'
              << "Duration:          " << FormatDuration(info.Duration()) << '\n'
              << "Start:             " << info.start_timestamp << " ns\n"
              << "End:               " << info.end_timestamp << " ns\n"
              << "Messages:          " << info.message_count << '\n'
              << "Closed cleanly:    " << (info.closed_cleanly ? "yes" : "no") << '\n'
              << "Dropped messages:  " << info.dropped_message_count << '\n'
              << "Duplicate copies:  " << info.duplicate_message_count << '\n';
    if (!info.error_message.empty()) {
        std::cout << "Recording error:    " << info.error_message << '\n';
    }
    std::cout << "Compression:       " << info.compression_mode;
    if (!info.compression_format.empty()) {
        std::cout << '/' << info.compression_format;
    }
    std::cout << "\n\n";

    std::cout << "File information:\n";
    for (const auto& file : info.files) {
        std::cout << "  " << file.path.filename().string() << "  size=" << file.size
                  << " messages=" << file.message_count << " compression=" << file.compression;
        if (!file.split_reason.empty()) {
            std::cout << " split_reason=" << file.split_reason;
        }
        std::cout << '\n';
    }

    std::cout << "\nTopic information:\n";
    for (const auto& channel : info.channels) {
        std::cout << "  Topic: " << channel.topic.topic << '\n'
                  << "    Type: " << channel.topic.msg_type << '\n'
                  << "    Messages: " << channel.message_count << '\n'
                  << "    Serialization: " << channel.topic.serialization_type << '\n'
                  << "    QoS:";
        if (channel.topic.qos.Empty()) {
            std::cout << " {}\n";
        } else {
            std::cout << '\n';
            for (const auto& [policy, value] : channel.topic.qos.policies) {
                std::cout << "      " << policy << ": " << value << '\n';
            }
        }
    }

    bool playable = info.closed_cleanly && info.version == 1 && !info.files.empty();
    uint64_t fileMessageCount = 0;
    for (const auto& file : info.files) {
        playable = playable && std::filesystem::is_regular_file(file.path) &&
                   file.size == std::filesystem::file_size(file.path);
        fileMessageCount += file.message_count;
    }
    playable = playable && fileMessageCount == info.message_count;
    std::cout << "\nSchema information:\n";
    for (const auto& schema : info.schemas) {
        std::cout << "  " << schema.descriptor.schema_name << " encoding=" << schema.descriptor.schema_encoding
                  << " hash=" << schema.descriptor.schema_hash << " size=" << schema.descriptor.schema_data.size()
                  << " valid=" << (schema.hash_valid ? "yes" : "no") << '\n';
        playable = playable && schema.hash_valid && !schema.descriptor.type_name.empty() &&
                   !schema.descriptor.serialization_type.empty() && !schema.descriptor.schema_name.empty() &&
                   !schema.descriptor.schema_encoding.empty() && !schema.descriptor.schema_data.empty() &&
                   !schema.descriptor.schema_hash.empty();
    }
    uint64_t channelMessageCount = 0;
    for (const auto& channel : info.channels) {
        channelMessageCount += channel.message_count;
        playable = playable && !channel.topic.topic.empty() && !channel.topic.msg_type.empty() &&
                   !channel.topic.serialization_type.empty() &&
                   channel.topic.msg_type == channel.topic.schema.type_name &&
                   channel.topic.serialization_type == channel.topic.schema.serialization_type &&
                   channel.topic.schema.schema_hash == ibmw::util::ComputeSchemaHash(channel.topic.schema.schema_data);
    }
    playable =
        playable && channelMessageCount == info.message_count && (info.message_count == 0 || !info.channels.empty());

    uint64_t readableMessageCount = 0;
    std::string playbackError;
    if (playable) {
        try {
            reader->ReadMessages({}, [&playable, &readableMessageCount](BagMessage&& message) {
                if (message.payload == nullptr) {
                    playable = false;
                    return false;
                }
                ++readableMessageCount;
                return true;
            });
            playable = playable && readableMessageCount == info.message_count;
        } catch (const std::exception& error) {
            playable = false;
            playbackError = error.what();
        }
    }
    if (!playbackError.empty()) {
        std::cout << "Playback validation error: " << playbackError << '\n';
    }
    std::cout << "\nComplete playback: " << (playable ? "yes" : "no") << '\n';
    return playable ? 0 : 1;
}

int RunConvert(int argc, const char* const* argv)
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
    std::cout << "Converted " << result.output_message_count << " message(s), " << result.channel_count
              << " channel(s), and " << result.schema_count << " schema(s) from " << result.input_storage_id << " to "
              << result.output_storage_id << " at '" << result.output_path.string() << "'.\n";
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

int RunPlay(int argc, const char* const* argv)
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
    const auto routeCompatible = [&playbackTypeSupportRegistry](const BagChannelInfo& channel,
                                                                const TopicAdvertisement& advertisement) {
        return CanTranscodePlayback(playbackTypeSupportRegistry, channel, advertisement);
    };
    const auto transcode = [&playbackTypeSupportRegistry](const TopicAdvertisement& advertisement,
                                                          const ibmw::transport::SerializedMessage& message) {
        return TranscodePlaybackMessage(playbackTypeSupportRegistry, advertisement, message);
    };
    std::vector<BagChannelInfo> outputChannels;
    const std::set<std::string> selectedTopics(options.topics.begin(), options.topics.end());
    for (auto channel : reader->Info().channels) {
        if (!selectedTopics.empty() && !selectedTopics.contains(channel.topic.topic)) {
            continue;
        }
        const auto remap = options.remaps.find(channel.topic.topic);
        if (remap != options.remaps.end()) {
            channel.topic.topic = remap->second;
        }
        outputChannels.emplace_back(std::move(channel));
    }
    auto playbackConfig = ResolvePlaybackConfig(options.config_file, outputChannels);
    const auto& playbackRoutes = playbackConfig.routes;
    const bool hasPlayerOwnedRoutes = std::any_of(playbackRoutes.begin(), playbackRoutes.end(),
                                                  [](const auto& route) { return !route.second.drivers.empty(); });
    std::map<std::string, std::string> runtimeRoutes;
    for (const auto& [key, route] : playbackRoutes) {
        if (route.runtime_id) {
            runtimeRoutes.emplace(key, *route.runtime_id);
        }
    }
    MW_ASSERT(options.wait_for_all_acked_seconds < 0.0 ||
                  std::any_of(playbackRoutes.begin(), playbackRoutes.end(),
                              [](const auto& route) { return route.second.drivers.contains("dds"); }),
              "--wait-for-all-acked requires a configured DDS playback route.");
    std::optional<TemporaryFileGuard> playerConfigGuard;
    std::unique_ptr<EngineGuard> playerEngineGuard;
    std::unique_ptr<PlayerOwnedPublisherRegistry> playerPublishers;
    if (hasPlayerOwnedRoutes) {
        LoadPlayerTypeSupportPackages(options.config_file, playbackTypeSupportRegistry);
        const auto configPath =
            WritePlayerConfig(options.config_file, outputChannels, playbackRoutes, options.log_level);
        playerConfigGuard.emplace(configPath);
        auto engine = std::make_unique<runtime::core::Engine>();
        engine->Initialize({.cfg_file_path = configPath.string()});
        playerEngineGuard = std::make_unique<EngineGuard>(std::move(engine));
        playerPublishers = std::make_unique<PlayerOwnedPublisherRegistry>(playerEngineGuard->Get().GetTransportBus(),
                                                                          playbackTypeSupportRegistry);
        for (const auto& channel : outputChannels) {
            const auto route = playbackRoutes.find(PlaybackTopicKey(channel.topic));
            if (route == playbackRoutes.end() || route->second.drivers.empty()) {
                continue;
            }
            playerPublishers->Register(channel, route->second.drivers, route->second.configured_qos);
        }
        playerEngineGuard->SetFuture(playerEngineGuard->Get().AsyncStart());
        constexpr std::chrono::milliseconds playerStartSettleTime(200);
        std::this_thread::sleep_for(playerStartSettleTime);
    }

    PlayerControl control(options.start_paused);
    g_stop_requested = false;
    g_pause_toggle_requested = false;
    SignalGuard signalGuard;
    KeyboardControlGuard keyboard(control, options.disable_keyboard_controls);
    std::jthread signalMonitor([&control, &options](std::stop_token stopToken) {
        while (!stopToken.stop_requested() && !control.IsStopped()) {
            if (g_pause_toggle_requested.exchange(false)) {
                control.TogglePause();
                if (options.log_level == "debug" || options.log_level == "info") {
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

    BagPlayer::EventCallback eventCallback;
    if (options.log_level == "debug" || options.log_level == "info") {
        eventCallback = [](std::string_view message) { PrintPlaybackLine(message); };
    }
    if (options.log_level == "debug") {
        std::ostringstream line;
        line << "Playback read-ahead queue: " << options.read_ahead_queue_size
             << ", selected topics: " << options.topics.size() << ", remaps: " << options.remaps.size();
        PrintPlaybackLine(line.str());
    }
    BagPlayer player(
        *reader,
        PlayerOptions{.read_ahead_queue_size = options.read_ahead_queue_size,
                      .rate = options.rate,
                      .topics = options.topics,
                      .loop = options.loop,
                      .remaps = options.remaps,
                      .delay_seconds = options.delay_seconds,
                      .start_paused = options.start_paused,
                      .start_offset_seconds = options.start_offset_seconds,
                      .runtime_routes = std::move(runtimeRoutes),
                      .runtime_registry_path = std::move(playbackConfig.runtime_registry_path)},
        control, std::move(eventCallback),
        [publisherRegistry = playerPublishers.get()](const TopicAdvertisement& advertisement) {
            return publisherRegistry != nullptr && publisherRegistry->Supports(advertisement);
        },
        [publisherRegistry = playerPublishers.get()](const TopicAdvertisement& advertisement,
                                                     const ibmw::transport::SerializedMessage& message) {
            MW_ASSERT(publisherRegistry != nullptr, "Player publisher registry is unavailable.");
            publisherRegistry->Publish(advertisement, message);
        },
        routeCompatible, transcode);
    {
        std::ostringstream line;
        line << "Playing bag '" << reader->Info().bag_path.string() << "' at " << options.rate << "x.";
        PrintPlaybackLine(line.str());
    }
    if (options.start_paused && (options.disable_keyboard_controls || ::isatty(STDIN_FILENO) == 0)) {
        PrintPlaybackLine("Playback starts paused: send SIGUSR2 to PID " + std::to_string(::getpid()) +
                          " to toggle pause.");
    }
    const uint64_t published = player.Play();
    if (options.wait_for_all_acked_seconds >= 0.0) {
        const auto timeout =
            std::chrono::milliseconds(static_cast<int64_t>(options.wait_for_all_acked_seconds * 1000.0));
        MW_ASSERT(playerPublishers == nullptr || playerPublishers->WaitForAcknowledgments(timeout),
                  "Timed out waiting for Player publisher acknowledgments.");
    }
    control.Stop();
    signalMonitor.request_stop();
    if (playerEngineGuard) {
        playerEngineGuard->Stop();
    }
    PrintPlaybackLine("Published " + std::to_string(published) + " message(s).");
    return 0;
}

int RunRecord(int argc, const char* const* argv)
{
    auto options = ParseRecordOptions(argc, argv);
    if (options.help_requested) {
        return 0;
    }
    SimpleLoggerLevelGuard loggerLevel(options.log_level);
    runtime::core::runtime_graph::TypeSupportRegistry typeSupportRegistry;
    const auto connection = LoadRecordConnection(options.discovery, typeSupportRegistry);
    RecordDiscovery discovery(options.discovery, typeSupportRegistry);
    CaptureGraph graph = discovery.Query(std::chrono::seconds(2));
    RecordTopicSelector selector({.explicit_topics = options.topics,
                                  .all = options.all,
                                  .regex = options.regex,
                                  .exclude_regex = options.exclude_regex,
                                  .include_hidden_topics = options.include_hidden_topics,
                                  .include_unpublished_topics = options.include_unpublished_topics,
                                  .ignore_leaf_topics = options.ignore_leaf_topics});
    auto selectedTopics = selector.Select(graph);
    ValidateCaptureSchemas(graph, selectedTopics);
    const auto topicHasPublisher = [&graph](std::string_view topic) {
        const auto advertisements = graph.Find(topic);
        return std::any_of(advertisements.begin(), advertisements.end(),
                           [](const auto& advertisement) { return advertisement.published; });
    };
    const auto topicsWithPublishers = [&topicHasPublisher](const std::set<std::string>& topics) {
        std::set<std::string> result;
        for (const auto& topic : topics) {
            if (topicHasPublisher(topic)) {
                result.emplace(topic);
            }
        }
        return result;
    };
    auto captureTopics = topicsWithPublishers(selectedTopics);
    if (options.use_sim_time && topicHasPublisher("/clock")) {
        captureTopics.emplace("/clock");
    }
    const auto loadTopicTypeSupport = [&graph, &typeSupportRegistry](const std::set<std::string>& topics) {
        // Native capture still needs schemas for the actual envelope format.
        // Only transcoding depends on serialization functions in the package.
        for (const auto& topic : topics) {
            for (const auto& endpoint : graph.Find(topic)) {
                if (endpoint.registry_advertisement && !endpoint.registry_advertisement->type_support_package.empty()) {
                    typeSupportRegistry.Load(endpoint.registry_advertisement->type_support_package);
                }
            }
        }
    };
    ValidateCaptureSchemas(graph, captureTopics);
    loadTopicTypeSupport(captureTopics);
    std::optional<TemporaryFileGuard> configGuard;
    ibmw::common::util::LoggerWrapper fallbackLogger;
    std::unique_ptr<EngineGuard> engineGuard;
    runtime::core::transport::SerializedTransportOperationsV2 operations;
    if (options.discovery.Network()) {
        const auto configPath = WriteRecorderConfig(connection, options.log_level);
        configGuard.emplace(configPath);
        auto engine = std::make_unique<runtime::core::Engine>();
        engine->Initialize({.cfg_file_path = configPath.string()});
        engineGuard = std::make_unique<EngineGuard>(std::move(engine));
        auto& bus = engineGuard->Get().GetTransportBus();
        for (const auto* driver : bus.GetUsedTransportDriver()) {
            if (driver->Name() != connection.driver) {
                continue;
            }
            const auto* capability = bus.GetSerializedTransportCapability(*driver);
            MW_ASSERT(
                capability && capability->HasValidContract() &&
                    capability->capture_mode == runtime::core::transport::SerializedCaptureMode::kNativeSerialized,
                "Recorder driver '{}' does not provide native serialized capture.", connection.driver);
            operations = capability->operations;
        }
        MW_ASSERT(operations.context, "Recorder driver '{}' is unavailable.", connection.driver);
    }
    const auto& captureLogger = engineGuard ? engineGuard->Get().GetLogger() : fallbackLogger;
    RecorderCoordinator* runtimeTapCoordinator = nullptr;
    std::mutex runtimeTapErrorMutex;
    std::optional<std::string> runtimeTapError;
    runtime::core::topic_io::RegistrySubscriptionRuntime registrySubscriptions;
    const RegistrySubscriptionFilter registryAvailable = [&registrySubscriptions](const auto& subscription) {
        return registrySubscriptions.Available(subscription);
    };
    BagCapturePlanner planner(
        graph,
        [&operations, &captureLogger, &registrySubscriptions, &runtimeTapCoordinator, &runtimeTapErrorMutex,
         &runtimeTapError](const CaptureEndpoint& endpoint) -> std::unique_ptr<SerializedMessageSource> {
            if (!endpoint.registry_advertisement) {
                MW_ASSERT(operations.supports_topic(operations.context, endpoint.topic),
                          "Driver '{}' does not support type '{}'.", endpoint.driver, endpoint.topic.msg_type);
                return std::make_unique<TransportSubscriptionSource>(
                    endpoint.driver, operations,
                    runtime::core::transport::SerializedSubscriberOptionsV2{.topic = endpoint.topic,
                                                                            .requested_qos = endpoint.topic.qos,
                                                                            .wire_topic_name = endpoint.wire_topic_name,
                                                                            .wire_type_name = endpoint.wire_type_name},
                    captureLogger);
            }
            if (endpoint.driver != "runtime-tap") {
                return registrySubscriptions.Create({*endpoint.registry_advertisement, endpoint.driver});
            }
            const auto& advertisement = *endpoint.registry_advertisement;
            MW_ASSERT(!advertisement.control_socket.empty(), "Registry topic '{}' has no Runtime Tap socket.",
                      endpoint.topic.topic);
            return std::make_unique<RuntimeTapSource>(
                advertisement, std::make_unique<UnixRuntimeTapClient>(
                                   advertisement.control_socket,
                                   [&runtimeTapCoordinator](uint64_t dropped) {
                                       if (runtimeTapCoordinator) {
                                           runtimeTapCoordinator->AddDroppedMessages(dropped);
                                       }
                                   },
                                   [&runtimeTapErrorMutex, &runtimeTapError](const std::string& error) {
                                       {
                                           std::lock_guard lock(runtimeTapErrorMutex);
                                           if (!runtimeTapError) {
                                               runtimeTapError = error;
                                           }
                                       }
                                       g_stop_requested = true;
                                   },
                                   captureLogger));
        },
        registryAvailable);

    RecorderCoordinator coordinator(
        RecorderCoordinator::Options{
            .storage = {.output_path = options.output,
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
                        .storage_config_file = options.storage_config_file},
            .queue = {.max_messages = 0,
                      .max_bytes = options.max_cache_size,
                      .full_policy = RecordQueue::FullPolicy::kDropNewest},
            .snapshot_mode = options.snapshot_mode},
        CreateStorage(options.storage_id));
    coordinator.Initialize();
    coordinator.Start();
    runtimeTapCoordinator = &coordinator;

    const auto registerUnpublishedChannels = [&topicHasPublisher, &graph,
                                              &coordinator](const std::set<std::string>& topics) {
        for (const auto& topic : topics) {
            if (topicHasPublisher(topic)) {
                continue;
            }
            for (const auto& advertisement : graph.Find(topic)) {
                if (advertisement.published || advertisement.topic.serialization_type.empty()) {
                    continue;
                }
                coordinator.RegisterChannel(StorageChannelDescriptor{.topic = advertisement.topic});
            }
        }
    };
    registerUnpublishedChannels(selectedTopics);

    std::cout << "Recording to '" << std::filesystem::absolute(options.output).string() << "' using "
              << options.storage_id << " storage\n";
    if (options.snapshot_mode) {
        std::cout << "Snapshot mode: send SIGUSR1 to PID " << ::getpid() << " to flush the current snapshot.\n";
    }
    if (options.start_paused) {
        std::cout << "Recording starts paused: send SIGUSR2 to PID " << ::getpid() << " to toggle pause.\n";
    }

    g_stop_requested = false;
    g_snapshot_requested = false;
    g_pause_toggle_requested = false;
    SignalGuard signalGuard;
    std::atomic<bool> recordingPaused{options.start_paused};
    std::atomic<bool> simTimeReceived{false};
    std::atomic<uint64_t> currentSimTime{0};
    std::atomic<bool> recordClock{selectedTopics.contains("/clock")};
    std::mutex conversionErrorMutex;
    std::optional<std::string> conversionError;
    const auto failConversion = [&conversionErrorMutex, &conversionError, &options](
                                    const ibmw::transport::SerializedMessage& message, std::string_view reason) {
        std::lock_guard lock(conversionErrorMutex);
        if (!conversionError) {
            conversionError = "Cannot transcode topic '" + message.topic.topic + "' type '" + message.topic.msg_type +
                              "' from '" + message.topic.serialization_type + "' to '" + options.serialization_format +
                              "': " + std::string(reason);
        }
        g_stop_requested = true;
    };
    const auto acceptMessage = [&recordingPaused, &typeSupportRegistry, &conversionErrorMutex, &conversionError,
                                &options, &failConversion, &coordinator, &currentSimTime, &simTimeReceived,
                                &recordClock](ibmw::transport::SerializedMessage&& message) {
        if (recordingPaused.load()) {
            return;
        }
        if (message.topic.schema.schema_hash.empty()) {
            const auto schema =
                typeSupportRegistry.FindSchema(message.topic.msg_type, message.topic.serialization_type);
            if (!schema) {
                std::lock_guard lock(conversionErrorMutex);
                if (!conversionError) {
                    conversionError = "No schema for received topic '" + message.topic.topic + "' type '" +
                                      message.topic.msg_type + "' format '" + message.topic.serialization_type + "'.";
                }
                g_stop_requested = true;
                return;
            }
            message.topic.schema = *schema;
        }
        if (options.serialization_format != "auto" &&
            message.topic.serialization_type != options.serialization_format) {
            const auto typeSupport = typeSupportRegistry.Find(message.topic.msg_type);
            const auto targetSchema =
                typeSupportRegistry.FindSchema(message.topic.msg_type, options.serialization_format);
            if (!typeSupport || !targetSchema ||
                !typeSupport.CheckSerializationTypeSupported(message.topic.serialization_type) ||
                !typeSupport.CheckSerializationTypeSupported(options.serialization_format)) {
                failConversion(message, "the loaded TypeSupport or target Schema is unavailable");
                return;
            }
            auto object = typeSupport.CreateSharedPtr();
            if (!typeSupport.Deserialize(message.topic.serialization_type, *message.payload->NativeHandle(),
                                         object.get())) {
                failConversion(message, "source deserialization failed");
                return;
            }
            std::string converted = typeSupport.SimpleSerialize(options.serialization_format, object.get());
            if (converted.empty()) {
                failConversion(message, "target serialization failed");
                return;
            }
            message.payload = MakeOwnedPayload(std::move(converted));
            message.topic.serialization_type = options.serialization_format;
            message.topic.schema = *targetSchema;
        }
        if (options.use_sim_time) {
            if (message.topic.topic == "/clock") {
                const auto timestamp = ExtractSimTime(message);
                if (!timestamp) {
                    coordinator.AddDroppedMessages();
                    return;
                }
                currentSimTime = *timestamp;
                simTimeReceived = true;
                message.publish_timestamp = *timestamp;
                message.receive_timestamp = *timestamp;
                if (!recordClock.load()) {
                    return;
                }
            } else if (!simTimeReceived.load()) {
                return;
            } else {
                message.publish_timestamp = currentSimTime.load();
                message.receive_timestamp = currentSimTime.load();
            }
        }
        if (coordinator.Accept(std::move(message)) == RecordQueue::PushResult::kClosed) {
            g_stop_requested = true;
        }
    };
    std::optional<DynamicCaptureController> controller;
    controller.emplace(acceptMessage, [](std::string_view topic, std::string_view description, bool started) {
        std::cout << "  " << (started ? "started " : "stopped ") << topic << " -> " << description << '\n';
    });
    const auto buildPlan = [&planner](std::string_view topic) { return planner.BuildPlan(topic); };
    controller->Reconcile(captureTopics, graph, buildPlan, registryAvailable);
    registrySubscriptions.StartPending();
    if (engineGuard) {
        engineGuard->SetFuture(engineGuard->Get().AsyncStart());
    }
    while (!g_stop_requested.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(options.polling_interval_ms));
        if (g_pause_toggle_requested.exchange(false)) {
            const bool paused = !recordingPaused.load();
            recordingPaused = paused;
            std::cout << (paused ? "Recording paused.\n" : "Recording resumed.\n");
        }
        if (g_snapshot_requested.exchange(false)) {
            if (options.snapshot_mode) {
                // Bounded, so a stuck storage does not keep the loop from stopping.
                if (coordinator.TriggerSnapshot(std::chrono::seconds(5))) {
                    std::cout << "Snapshot completed.\n";
                } else {
                    std::cout << "Snapshot is still being written.\n";
                }
            } else {
                std::cout << "Ignoring SIGUSR1 because snapshot mode is disabled.\n";
            }
        }
        if (options.no_discovery) {
            continue;
        }
        graph = discovery.Query();
        selectedTopics = selector.Select(graph);
        ValidateCaptureSchemas(graph, selectedTopics);
        registerUnpublishedChannels(selectedTopics);
        recordClock = selectedTopics.contains("/clock");
        captureTopics = topicsWithPublishers(selectedTopics);
        if (options.use_sim_time && topicHasPublisher("/clock")) {
            captureTopics.emplace("/clock");
        }
        ValidateCaptureSchemas(graph, captureTopics);
        loadTopicTypeSupport(captureTopics);
        controller->Reconcile(captureTopics, graph, buildPlan, registryAvailable);
        registrySubscriptions.StartPending();
    }
    std::exception_ptr sourceStopError;
    try {
        controller->StopAll();
    } catch (...) {
        sourceStopError = std::current_exception();
    }
    runtimeTapCoordinator = nullptr;
    controller.reset();
    try {
        registrySubscriptions.Stop();
    } catch (...) {
        if (!sourceStopError) {
            sourceStopError = std::current_exception();
        }
    }
    std::exception_ptr coordinatorCloseError;
    try {
        coordinator.Close();
    } catch (...) {
        coordinatorCloseError = std::current_exception();
    }
    std::exception_ptr engineStopError;
    if (engineGuard) {
        try {
            engineGuard->Stop();
        } catch (...) {
            engineStopError = std::current_exception();
        }
    }
    {
        std::lock_guard lock(conversionErrorMutex);
        MW_ASSERT(!conversionError, "{}", conversionError.value_or(""));
    }
    {
        std::lock_guard lock(runtimeTapErrorMutex);
        MW_ASSERT(!runtimeTapError, "{}", runtimeTapError.value_or(""));
    }
    if (sourceStopError) {
        std::rethrow_exception(sourceStopError);
    }
    if (coordinatorCloseError) {
        std::rethrow_exception(coordinatorCloseError);
    }
    if (engineStopError) {
        std::rethrow_exception(engineStopError);
    }

    const auto& summary = coordinator.Summary();
    std::cout << "Recorded " << summary.message_count << " message(s) to '" << summary.output_path.string() << "'.\n";
    if (const auto conflicts = coordinator.SchemaConflictMessages(); conflicts != 0) {
        std::cerr << "Warning: dropped " << conflicts
                  << " message(s) whose Schema conflicts with the one recorded for the same type.\n";
    }
    return 0;
}

} // namespace

} // namespace ibmw::extensions::record_playback_extension

extern "C" int IbmwRunBagCommand(int argc, const char* const* argv)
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
