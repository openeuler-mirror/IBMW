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

#include "topic_check.h"

namespace ibmw::cli::doctor {

// One policy observation, not a claim that an entire connection works.
struct QosCheckResult {
    discovery::DiscoverySource source;
    std::string driver;
    std::string topic;
    std::string type;
    std::string publisher;
    std::string subscriber;
    std::string policy;
    std::string offered;
    std::string requested;
    CheckStatus status = CheckStatus::kSkipped;
    std::string message;
};

std::vector<QosCheckResult> CheckQos(const discovery::DiscoverySnapshot& snapshot, bool include_hidden = false);

} // namespace ibmw::cli::doctor
