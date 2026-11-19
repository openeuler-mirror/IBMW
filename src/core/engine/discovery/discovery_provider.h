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

#include <chrono>
#include <memory>
#include <vector>

#include "extension_api/ibmw_discovery_provider.h"

namespace ibmw::discovery {

// Returns nullptr when the selected backend plugin is not installed.
std::unique_ptr<DiscoveryProvider> CreateDiscoveryProvider(DiscoveryBackend backend);
DiscoverySnapshot Discover(const std::vector<DiscoveryOptions>& sources,
                           std::chrono::milliseconds timeout = std::chrono::seconds(2));

} // namespace ibmw::discovery
