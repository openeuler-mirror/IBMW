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

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "record_playback_ext/coordinator/record_discovery.h"

// Command-line options of the ibmw bag sub-commands and their parsers.
namespace ibmw::extensions::record_playback_extension::bag_cli {

inline constexpr size_t BAG_CLI_DEFAULT_CACHE_BYTES = 100 * 1024 * 1024;
inline constexpr size_t BAG_CLI_DEFAULT_READ_AHEAD = 1000;
inline constexpr uint32_t BAG_CLI_DEFAULT_POLLING_MS = 100;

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
    uint32_t polling_interval_ms = BAG_CLI_DEFAULT_POLLING_MS;
    std::string storage_id = "mcap";
    std::string serialization_format = "auto";
    uint64_t max_bag_size = 0;
    double max_bag_duration_seconds = 0.0;
    size_t max_cache_size = BAG_CLI_DEFAULT_CACHE_BYTES;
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

struct InfoCliOptions {
    std::filesystem::path bag_path;
    std::string storage_id;
    bool help_requested = false;
};

struct PlayCliOptions {
    std::filesystem::path bag_path;
    std::string storage_id;
    size_t read_ahead_queue_size = BAG_CLI_DEFAULT_READ_AHEAD;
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

void PrintBagUsage();
RecordCliOptions ParseRecordOptions(int argc, const char* const * argv);
InfoCliOptions ParseInfoOptions(int argc, const char* const * argv);
PlayCliOptions ParsePlayOptions(int argc, const char* const * argv);
ConvertCliOptions ParseConvertOptions(int argc, const char* const * argv);

} // namespace ibmw::extensions::record_playback_extension::bag_cli
