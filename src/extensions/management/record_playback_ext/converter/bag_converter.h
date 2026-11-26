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

#include <cstdint>
#include <filesystem>
#include <string>

#include "record_playback_ext/storage/storage.h"

namespace ibmw::extensions::record_playback_extension {

struct BagConvertOptions {
    std::filesystem::path input_path;
    std::string input_format = "auto";
    std::string output_format = "ibmw";
    std::string input_storage_id;
    std::filesystem::path input_storage_config_file;
    StorageOptions output;
};

struct BagConvertResult {
    std::string input_storage_id;
    std::string output_storage_id;
    std::filesystem::path output_path;
    uint64_t input_message_count = 0;
    uint64_t output_message_count = 0;
    size_t schema_count = 0;
    size_t channel_count = 0;
    bool input_closed_cleanly = false;
};

BagConvertResult ConvertBag(const BagConvertOptions& options);

} // namespace ibmw::extensions::record_playback_extension
