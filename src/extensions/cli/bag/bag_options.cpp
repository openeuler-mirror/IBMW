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

#include "bag_options.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>

#include "base/exception.h"

namespace ibmw::extensions::record_playback_extension::bag_cli {

namespace {

constexpr int FIRST_SUBCOMMAND_ARG = 2;

// The argument list of one sub-command; `index` is the next unread argument.
struct ArgCursor {
    int argc;
    const char* const* argv;
    int index;
};

// One option of a table-driven parser. A flag has an empty `valueHint`; an
// option with a value accepts "<name> <value>" and "--long=<value>".
// `inlineLabelIsArgument` selects the option name shown in value errors of
// the "--long=<value>" form: the whole argument or only the long name.
template <typename Options>
struct OptionSpec {
    std::string_view shortName;
    std::string_view longName;
    std::string_view valueHint;
    void (*apply)(Options& options, std::string_view value, std::string_view label);
    bool inlineLabelIsArgument = false;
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

bool IsHelpOption(std::string_view argument)
{
    return argument == "-h" || argument == "--help";
}

bool IsOptionLike(std::string_view argument)
{
    return !argument.empty() && argument.front() == '-';
}

bool IsInlineOption(std::string_view argument, std::string_view longName)
{
    return argument.size() > longName.size() && argument.starts_with(longName) && argument[longName.size()] == '=';
}

// Applies `argument` when it names an option of `specs`, consuming a separate
// value from `args`. Returns false for an argument the table does not know.
template <typename Options, size_t N>
bool ApplyTableOption(const std::array<OptionSpec<Options>, N>& specs, const std::string& argument, ArgCursor& args,
                      Options& options)
{
    for (const auto& spec : specs) {
        const bool named = argument == spec.longName || (!spec.shortName.empty() && argument == spec.shortName);
        if (named && spec.valueHint.empty()) {
            spec.apply(options, {}, argument);
            return true;
        }
        if (named) {
            MW_ASSERT(args.index < args.argc, "{} requires {}.", argument, spec.valueHint);
            spec.apply(options, args.argv[args.index++], argument);
            return true;
        }
        if (!spec.valueHint.empty() && IsInlineOption(argument, spec.longName)) {
            const std::string_view value = std::string_view(argument).substr(spec.longName.size() + 1);
            spec.apply(options, value, spec.inlineLabelIsArgument ? std::string_view(argument) : spec.longName);
            return true;
        }
    }
    return false;
}

const std::set<std::string>& LogLevels()
{
    static const std::set<std::string> logLevels{"debug", "info", "warn", "error", "fatal"};
    return logLevels;
}

using RecordSpec = OptionSpec<RecordCliOptions>;

// "--long=<value>" errors of bag record name the whole argument.
constexpr auto RECORD_OPTION_SPECS = std::to_array<RecordSpec>({
    {"-o", "--output", "a path", [](RecordCliOptions& o, std::string_view v, std::string_view) { o.output = v; }, true},
    {"-a", "--all", "", [](RecordCliOptions& o, std::string_view, std::string_view) { o.all = true; }, true},
    {"-e", "--regex", "a regular expression",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.regex = v; }, true},
    {"-x", "--exclude", "a regular expression",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.exclude_regex = v; }, true},
    {"", "--include-unpublished-topics", "",
     [](RecordCliOptions& o, std::string_view, std::string_view) { o.include_unpublished_topics = true; }, true},
    {"", "--include-hidden-topics", "",
     [](RecordCliOptions& o, std::string_view, std::string_view) { o.include_hidden_topics = true; }, true},
    {"", "--ignore-leaf-topics", "",
     [](RecordCliOptions& o, std::string_view, std::string_view) { o.ignore_leaf_topics = true; }, true},
    {"", "--no-discovery", "", [](RecordCliOptions& o, std::string_view, std::string_view) { o.no_discovery = true; },
     true},
    {"-p", "--polling-interval", "milliseconds",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) {
         o.polling_interval_ms = ParseUnsigned<uint32_t>(v, l);
     },
     true},
    {"-s", "--storage", "a storage ID",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.storage_id = v; }, true},
    {"-f", "--serialization-format", "a format",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.serialization_format = v; }, true},
    {"-b", "--max-bag-size", "bytes",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) {
         o.max_bag_size = ParseUnsigned<uint64_t>(v, l);
     },
     true},
    {"-d", "--max-bag-duration", "seconds",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) {
         o.max_bag_duration_seconds = ParseDouble(v, l);
     },
     true},
    {"", "--max-cache-size", "bytes",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) { o.max_cache_size = ParseSize(v, l); }, true},
    {"", "--compression-mode", "a mode",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.compression_mode = v; }, true},
    {"", "--compression-format", "a format",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.compression_format = v; }, true},
    {"", "--compression-queue-size", "a count",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) { o.compression_queue_size = ParseSize(v, l); },
     true},
    {"", "--compression-threads", "a count",
     [](RecordCliOptions& o, std::string_view v, std::string_view l) { o.compression_threads = ParseSize(v, l); },
     true},
    {"", "--snapshot-mode", "", [](RecordCliOptions& o, std::string_view, std::string_view) { o.snapshot_mode = true; },
     true},
    {"", "--storage-preset-profile", "a profile",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.storage_preset_profile = v; }, true},
    {"", "--storage-config-file", "a path",
     [](RecordCliOptions& o, std::string_view v, std::string_view) { o.storage_config_file = v; }, true},
    {"", "--start-paused", "", [](RecordCliOptions& o, std::string_view, std::string_view) { o.start_paused = true; },
     true},
    {"", "--use-sim-time", "", [](RecordCliOptions& o, std::string_view, std::string_view) { o.use_sim_time = true; },
     true},
    {"", "--log-level", "a level", [](RecordCliOptions& o, std::string_view v, std::string_view) { o.log_level = v; },
     true},
});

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

using PlaySpec = OptionSpec<PlayCliOptions>;

// "--long=<value>" errors of bag play name only the long option.
constexpr auto PLAY_OPTION_SPECS = std::to_array<PlaySpec>({
    {"-s", "--storage", "a storage ID",
     [](PlayCliOptions& o, std::string_view v, std::string_view) { o.storage_id = v; }},
    {"", "--read-ahead-queue-size", "a count",
     [](PlayCliOptions& o, std::string_view v, std::string_view l) { o.read_ahead_queue_size = ParseSize(v, l); }},
    {"-r", "--rate", "a factor",
     [](PlayCliOptions& o, std::string_view v, std::string_view l) { o.rate = ParseDouble(v, l); }},
    {"-l", "--loop", "", [](PlayCliOptions& o, std::string_view, std::string_view) { o.loop = true; }},
    {"-m", "--remap", "from:=to", [](PlayCliOptions& o, std::string_view v, std::string_view) { ParseRemap(v, o); }},
    {"-d", "--delay", "seconds",
     [](PlayCliOptions& o, std::string_view v, std::string_view l) { o.delay_seconds = ParseDouble(v, l); }},
    {"", "--disable-keyboard-controls", "",
     [](PlayCliOptions& o, std::string_view, std::string_view) { o.disable_keyboard_controls = true; }},
    {"-p", "--start-paused", "", [](PlayCliOptions& o, std::string_view, std::string_view) { o.start_paused = true; }},
    {"", "--start-offset", "seconds",
     [](PlayCliOptions& o, std::string_view v, std::string_view l) { o.start_offset_seconds = ParseDouble(v, l); }},
    {"", "--config-file", "a path", [](PlayCliOptions& o, std::string_view v, std::string_view) { o.config_file = v; }},
    {"", "--storage-config-file", "a path",
     [](PlayCliOptions& o, std::string_view v, std::string_view) { o.storage_config_file = v; }},
    {"", "--wait-for-all-acked", "seconds",
     [](PlayCliOptions& o, std::string_view v, std::string_view l) {
         o.wait_for_all_acked_seconds = ParseDouble(v, l);
     }},
    {"", "--log-level", "a level", [](PlayCliOptions& o, std::string_view v, std::string_view) { o.log_level = v; }},
});

void SetConvertInput(ConvertCliOptions& options, std::string_view value)
{
    MW_ASSERT(options.input.empty(), "bag convert accepts one input bag.");
    options.input = value;
}

void SetConvertOutput(ConvertCliOptions& options, std::string_view value)
{
    MW_ASSERT(options.output.empty(), "bag convert accepts one output bag.");
    options.output = value;
}

using ConvertSpec = OptionSpec<ConvertCliOptions>;

// "--long=<value>" errors of bag convert name the long option, except
// --max-bag-size, which names the whole argument.
constexpr auto CONVERT_OPTION_SPECS = std::to_array<ConvertSpec>({
    {"-i", "--input", "a bag path",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { SetConvertInput(o, v); }},
    {"-o", "--output", "a bag path",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { SetConvertOutput(o, v); }},
    {"", "--input-format", "a format",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.input_format = v; }},
    {"", "--output-format", "a format",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.output_format = v; }},
    {"-s", "--storage", "a storage ID",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.storage_id = v; }},
    {"", "--input-storage", "a storage ID",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.input_storage_id = v; }},
    {"-b", "--max-bag-size", "bytes",
     [](ConvertCliOptions& o, std::string_view v, std::string_view l) {
         o.max_bag_size = ParseUnsigned<uint64_t>(v, l);
     },
     true},
    {"-d", "--max-bag-duration", "seconds",
     [](ConvertCliOptions& o, std::string_view v, std::string_view l) {
         o.max_bag_duration_seconds = ParseDouble(v, l);
     }},
    {"", "--compression-mode", "a mode",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.compression_mode = v; }},
    {"", "--compression-format", "a format",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.compression_format = v; }},
    {"", "--compression-queue-size", "a count",
     [](ConvertCliOptions& o, std::string_view v, std::string_view l) { o.compression_queue_size = ParseSize(v, l); }},
    {"", "--compression-threads", "a count",
     [](ConvertCliOptions& o, std::string_view v, std::string_view l) { o.compression_threads = ParseSize(v, l); }},
    {"", "--storage-preset-profile", "a profile",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.storage_preset_profile = v; }},
    {"", "--input-storage-config-file", "a path",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.input_storage_config_file = v; }},
    {"", "--storage-config-file", "a path",
     [](ConvertCliOptions& o, std::string_view v, std::string_view) { o.storage_config_file = v; }},
});

bool IsValidCompressionMode(const std::string& mode)
{
    return mode == "none" || mode == "file" || mode == "message";
}

bool IsValidCompressionFormat(const std::string& format)
{
    return format == "zstd" || format == "lz4";
}

bool IsMissingOrRegularFile(const std::filesystem::path& path)
{
    return path.empty() || std::filesystem::is_regular_file(path);
}

void ValidateRecordStorageOptions(const RecordCliOptions& options)
{
    MW_ASSERT(options.storage_id == "mcap" || options.storage_id == "sqlite3", "Storage must be mcap or sqlite3.");
    MW_ASSERT(!options.serialization_format.empty(), "Serialization format cannot be empty.");
    MW_ASSERT(options.max_bag_duration_seconds >= 0.0, "Max bag duration cannot be negative.");
    MW_ASSERT(IsValidCompressionMode(options.compression_mode), "Unsupported compression mode '{}'.",
              options.compression_mode);
    MW_ASSERT(options.compression_mode == "none" || IsValidCompressionFormat(options.compression_format),
              "Compression mode requires zstd or lz4 format.");
    MW_ASSERT(options.storage_id == "mcap" || options.compression_mode == "none",
              "Compression is only supported by MCAP storage.");
    MW_ASSERT(options.compression_queue_size > 0, "Compression queue size must be greater than zero.");
    MW_ASSERT(options.max_cache_size > 0,
              "Max cache size must be greater than zero; synchronous recording is "
              "unsupported.");
}

void ValidateRecordOptions(const RecordCliOptions& options)
{
    MW_ASSERT(!options.topics.empty() || options.all || !options.regex.empty(),
              "bag record requires topics, --all, or --regex.");
    options.discovery.Validate();
    MW_ASSERT(options.discovery.source.backend != ibmw::discovery::DiscoveryBackend::kDds || !options.use_sim_time,
              "--use-sim-time requires logical /clock names; raw DDS recording does not remap topics.");
    MW_ASSERT(options.polling_interval_ms > 0, "Polling interval must be greater than zero.");
    ValidateRecordStorageOptions(options);
    MW_ASSERT(LogLevels().contains(options.log_level), "Invalid log level.");
    MW_ASSERT(IsMissingOrRegularFile(options.storage_config_file), "Storage config file does not exist.");
}

void ValidatePlayOptions(const PlayCliOptions& options)
{
    MW_ASSERT(!options.bag_path.empty(), "bag play requires a bag path.");
    MW_ASSERT(options.read_ahead_queue_size > 0, "Read-ahead queue cannot be zero.");
    MW_ASSERT(options.rate > 0.0, "Playback rate must be greater than zero.");
    MW_ASSERT(options.delay_seconds >= 0.0, "Playback delay cannot be negative.");
    MW_ASSERT(options.start_offset_seconds >= 0.0, "Playback start offset cannot be negative.");
    MW_ASSERT(options.wait_for_all_acked_seconds >= -1.0, "Acknowledgment timeout cannot be less than -1.");
    MW_ASSERT(LogLevels().contains(options.log_level), "Unsupported log level '{}'.", options.log_level);
    MW_ASSERT(!options.config_file.empty(), "bag play requires --config-file.");
    MW_ASSERT(std::filesystem::is_regular_file(options.config_file), "Player config file does not exist.");
    MW_ASSERT(IsMissingOrRegularFile(options.storage_config_file), "Storage config file does not exist.");
}

void ValidateConvertFormats(const ConvertCliOptions& options)
{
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
}

void ValidateConvertOptions(const ConvertCliOptions& options)
{
    ValidateConvertFormats(options);
    MW_ASSERT(IsValidCompressionMode(options.compression_mode), "Unsupported compression mode '{}'.",
              options.compression_mode);
    MW_ASSERT(options.compression_mode == "none" || options.storage_id == "mcap",
              "Compression is only supported for MCAP output.");
    MW_ASSERT(options.compression_mode == "none" || IsValidCompressionFormat(options.compression_format),
              "Compression requires zstd or lz4.");
    MW_ASSERT(options.compression_mode != "none" || options.compression_format.empty(),
              "Compression format requires a compression mode.");
    MW_ASSERT(options.compression_mode == "none" || options.compression_queue_size > 0,
              "Compression queue size cannot be zero.");
    MW_ASSERT(IsMissingOrRegularFile(options.input_storage_config_file), "Input storage config file does not exist.");
    MW_ASSERT(IsMissingOrRegularFile(options.storage_config_file), "Output storage config file does not exist.");
}

// "--topics" takes every following argument up to the next option.
void ParsePlayTopics(ArgCursor& args, PlayCliOptions& options)
{
    MW_ASSERT(!options.bag_path.empty(), "Place the bag path before --topics.");
    const size_t previousSize = options.topics.size();
    while (args.index < args.argc && args.argv[args.index][0] != '-') {
        options.topics.emplace_back(args.argv[args.index++]);
    }
    MW_ASSERT(options.topics.size() != previousSize, "--topics requires at least one topic.");
}

void PrintRecordUsage()
{
    std::cout << "Record selection:\n"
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
                 "  --log-level <level>               debug/info/warn/error/fatal\n\n";
}

void PrintPlayUsage()
{
    std::cout << "Play:\n"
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
                 "  --log-level <level>               debug/info/warn/error/fatal\n\n";
}

void PrintConvertUsage()
{
    std::cout << "Convert:\n"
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

} // namespace

void PrintBagUsage()
{
    std::cout << "Usage:\n"
                 "  ibmw bag record <topic> [<topic> ...] [options]\n"
                 "  ibmw bag record -a [options]\n"
                 "  ibmw bag info <bag_directory>\n"
                 "  ibmw bag play <bag_directory>\n"
                 "  ibmw bag convert <input_bag> -o <output_bag> [options]\n\n";
    PrintRecordUsage();
    std::cout << "Info:\n"
                 "  -s, --storage <id>                Require a storage plugin ID\n\n";
    PrintPlayUsage();
    PrintConvertUsage();
}

RecordCliOptions ParseRecordOptions(int argc, const char* const* argv)
{
    RecordCliOptions options;
    ArgCursor args{argc, argv, FIRST_SUBCOMMAND_ARG};
    while (args.index < argc) {
        int discoveryIndex = args.index;
        const std::string argument = argv[args.index++];
        if (options.discovery.ParseArgument(discoveryIndex, argc, argv)) {
            // The discovery parser may consume a value after the option.
            args.index = discoveryIndex + 1;
            continue;
        }
        if (ApplyTableOption(RECORD_OPTION_SPECS, argument, args, options)) {
            continue;
        }
        if (IsHelpOption(argument)) {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        }
        MW_ASSERT(!IsOptionLike(argument), "Unsupported bag record option '{}'.", argument);
        options.topics.emplace_back(argument);
    }
    ValidateRecordOptions(options);
    if (options.output.empty()) {
        options.output = DefaultOutputPath();
    }
    return options;
}

InfoCliOptions ParseInfoOptions(int argc, const char* const* argv)
{
    InfoCliOptions options;
    int index = FIRST_SUBCOMMAND_ARG;
    while (index < argc) {
        const std::string argument = argv[index++];
        if (argument == "-s" || argument == "--storage") {
            MW_ASSERT(index < argc, "{} requires a storage ID.", argument);
            options.storage_id = argv[index++];
            continue;
        }
        if (argument.starts_with("--storage=")) {
            options.storage_id = argument.substr(std::string("--storage=").size());
            continue;
        }
        if (IsHelpOption(argument)) {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        }
        MW_ASSERT(!IsOptionLike(argument), "Unsupported bag info option '{}'.", argument);
        MW_ASSERT(options.bag_path.empty(), "bag info accepts one bag path.");
        options.bag_path = argument;
    }
    MW_ASSERT(!options.bag_path.empty(), "bag info requires a bag path.");
    return options;
}

PlayCliOptions ParsePlayOptions(int argc, const char* const* argv)
{
    PlayCliOptions options;
    ArgCursor args{argc, argv, FIRST_SUBCOMMAND_ARG};
    while (args.index < argc) {
        const std::string argument = argv[args.index++];
        if (argument == "--topics") {
            ParsePlayTopics(args, options);
            continue;
        }
        if (ApplyTableOption(PLAY_OPTION_SPECS, argument, args, options)) {
            continue;
        }
        if (IsHelpOption(argument)) {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        }
        MW_ASSERT(!IsOptionLike(argument), "Unsupported bag play option '{}'.", argument);
        MW_ASSERT(options.bag_path.empty(), "bag play accepts one bag path.");
        options.bag_path = argument;
    }
    ValidatePlayOptions(options);
    return options;
}

ConvertCliOptions ParseConvertOptions(int argc, const char* const* argv)
{
    ConvertCliOptions options;
    ArgCursor args{argc, argv, FIRST_SUBCOMMAND_ARG};
    while (args.index < argc) {
        const std::string argument = argv[args.index++];
        if (ApplyTableOption(CONVERT_OPTION_SPECS, argument, args, options)) {
            continue;
        }
        if (IsHelpOption(argument)) {
            PrintBagUsage();
            options.help_requested = true;
            return options;
        }
        MW_ASSERT(!IsOptionLike(argument), "Unsupported bag convert option '{}'.", argument);
        SetConvertInput(options, argument);
    }
    ValidateConvertOptions(options);
    return options;
}

} // namespace ibmw::extensions::record_playback_extension::bag_cli
