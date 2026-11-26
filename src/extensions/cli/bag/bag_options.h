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
    bool helpRequested = false;
    bool all = false;
    std::string regex;
    std::string excludeRegex;
    bool includeUnpublishedTopics = false;
    bool includeHiddenTopics = false;
    bool ignoreLeafTopics = false;
    bool noDiscovery = false;
    RecordDiscoveryOptions discovery;
    uint32_t pollingIntervalMs = BAG_CLI_DEFAULT_POLLING_MS;
    std::string storageId = "mcap";
    std::string serializationFormat = "auto";
    uint64_t maxBagSize = 0;
    double maxBagDurationSeconds = 0.0;
    size_t maxCacheSize = BAG_CLI_DEFAULT_CACHE_BYTES;
    std::string compressionMode = "none";
    std::string compressionFormat;
    size_t compressionQueueSize = 1;
    size_t compressionThreads = 1;
    bool snapshotMode = false;
    std::string storagePresetProfile;
    std::filesystem::path storageConfigFile;
    bool startPaused = false;
    bool useSimTime = false;
    std::string logLevel = "info";
};

struct InfoCliOptions {
    std::filesystem::path bagPath;
    std::string storageId;
    bool helpRequested = false;
};

struct PlayCliOptions {
    std::filesystem::path bagPath;
    std::string storageId;
    size_t readAheadQueueSize = BAG_CLI_DEFAULT_READ_AHEAD;
    double rate = 1.0;
    std::vector<std::string> topics;
    bool loop = false;
    std::map<std::string, std::string> remaps;
    double delaySeconds = 0.0;
    bool disableKeyboardControls = false;
    bool startPaused = false;
    double startOffsetSeconds = 0.0;
    std::string logLevel = "info";
    std::filesystem::path configFile;
    std::filesystem::path storageConfigFile;
    double waitForAllAckedSeconds = -1.0;
    bool helpRequested = false;
};

struct ConvertCliOptions {
    std::filesystem::path input;
    std::filesystem::path output;
    std::string inputFormat = "auto";
    std::string outputFormat = "ibmw";
    std::string inputStorageId;
    std::string storageId = "mcap";
    uint64_t maxBagSize = 0;
    double maxBagDurationSeconds = 0.0;
    std::string compressionMode = "none";
    std::string compressionFormat;
    size_t compressionQueueSize = 1;
    size_t compressionThreads = 1;
    std::string storagePresetProfile;
    std::filesystem::path inputStorageConfigFile;
    std::filesystem::path storageConfigFile;
    bool helpRequested = false;
};

void PrintBagUsage();
RecordCliOptions ParseRecordOptions(int argc, const char* const * argv);
InfoCliOptions ParseInfoOptions(int argc, const char* const * argv);
PlayCliOptions ParsePlayOptions(int argc, const char* const * argv);
ConvertCliOptions ParseConvertOptions(int argc, const char* const * argv);

} // namespace ibmw::extensions::record_playback_extension::bag_cli
