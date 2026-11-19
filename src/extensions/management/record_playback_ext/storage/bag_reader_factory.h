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

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "record_playback_ext/storage/bag_reader.h"

namespace ibmw::extensions::record_playback_extension {

using BagReaderPluginFactory = std::function<std::unique_ptr<BagReader>()>;

__attribute__((visibility("default"))) void RegisterBagReaderPlugin(std::string storage_id,
                                                                    BagReaderPluginFactory factory);

__attribute__((visibility("default"))) std::unique_ptr<BagReader> CreateBagReader(
    const std::filesystem::path& bag_path, const ReaderOpenOptions& options = {});

__attribute__((visibility("default"))) std::vector<std::string> AvailableBagReaderPlugins();

} // namespace ibmw::extensions::record_playback_extension
