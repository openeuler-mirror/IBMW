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
#include <string_view>
#include <vector>

#include "record_playback_ext/storage/storage.h"

namespace ibmw::extensions::record_playback_extension {

using StoragePluginFactory =
    std::function<std::unique_ptr<Storage>()>;

__attribute__((visibility("default"))) void RegisterStoragePlugin(
    std::string storage_id,
    StoragePluginFactory factory);

__attribute__((visibility("default"))) std::unique_ptr<Storage> CreateStorage(
    std::string_view storage_id);

__attribute__((visibility("default"))) std::vector<std::string>
AvailableStoragePlugins();

}  // namespace ibmw::extensions::record_playback_extension
