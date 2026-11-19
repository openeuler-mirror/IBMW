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
#include <string>
#include <vector>

#include "extension_api/ibmw_module_lifecycle.h"
#include "topic_check.h"

namespace ibmw::cli::doctor {

struct ModuleCheckResult {
    std::string module;
    std::string kind;
    std::string phase;
    CheckStatus status = CheckStatus::kSkipped;
    std::string message;
    uint64_t updated_at_unix_ms = 0;
};

// Only evaluate recorded initialization/start outcomes. Malformed snapshots
// throw a query-data error; they are not module faults or UNKNOWN check items.
std::vector<ModuleCheckResult> CheckModuleLifecycle(const std::vector<extension::ModuleLifecycleStatus>& snapshot);

} // namespace ibmw::cli::doctor
