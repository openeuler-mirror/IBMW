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
#include <string>
#include <vector>

#include "extension_api/ibmw_discovery.h"

namespace ibmw::cli::doctor {

enum class CheckStatus { kOk, kWarning, kUnknown, kSkipped };

struct TopicCheckResult {
    discovery::DiscoverySource source;
    std::string topic;
    std::string type;
    size_t publishers = 0;
    size_t subscribers = 0;
    CheckStatus status = CheckStatus::kSkipped;
    std::string message;
};

// Checks observed endpoint presence only, not QoS or data delivery. Sources,
// domains, observer configurations, logical/wire names and types stay separate.
std::vector<TopicCheckResult> CheckTopics(const discovery::DiscoverySnapshot& snapshot, bool include_hidden = false);

} // namespace ibmw::cli::doctor
