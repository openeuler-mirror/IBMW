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

#include "module_check.h"

#include <algorithm>
#include <stdexcept>

namespace ibmw::cli::doctor {
namespace {
using extension::ModuleLifecycleKind;
using extension::ModuleLifecyclePhase;
using extension::ModuleLifecycleResult;
using extension::ModuleLifecycleStatus;

// App contexts have no start phase; a managed module starts only after a successful initialization.
bool HasValidPhaseResults(const ModuleLifecycleStatus& item)
{
    if (item.kind == ModuleLifecycleKind::kAppContext) {
        return item.start == ModuleLifecycleResult::kNotApplicable;
    }
    return item.start != ModuleLifecycleResult::kNotApplicable &&
           (item.initialize == ModuleLifecycleResult::kSucceeded || item.start == ModuleLifecycleResult::kNotAttempted);
}

// A recorded failure must belong to a phase whose result is failed.
bool HasValidFailure(const ModuleLifecycleStatus& item)
{
    if (!item.failure) {
        return true;
    }
    if (item.failure->phase == ModuleLifecyclePhase::kInitialize) {
        return item.initialize == ModuleLifecycleResult::kFailed;
    }
    if (item.failure->phase == ModuleLifecyclePhase::kStart) {
        return item.start == ModuleLifecycleResult::kFailed;
    }
    return false;
}

void Validate(const ModuleLifecycleStatus& item)
{
    const bool knownKind = item.kind == ModuleLifecycleKind::kManaged || item.kind == ModuleLifecycleKind::kAppContext;
    const bool valid = !item.module_name.empty() && knownKind &&
                       item.initialize != ModuleLifecycleResult::kNotApplicable && HasValidPhaseResults(item) &&
                       HasValidFailure(item);
    if (!valid) {
        throw std::invalid_argument("Invalid lifecycle record for module '" + item.module_name + "'.");
    }
}

ModuleCheckResult CheckPhase(const ModuleLifecycleStatus& item, ModuleLifecyclePhase phase)
{
    const bool initialize = phase == ModuleLifecyclePhase::kInitialize;
    const auto outcome = initialize ? item.initialize : item.start;
    ModuleCheckResult result{.module = item.module_name,
                             .kind = item.kind == ModuleLifecycleKind::kManaged ? "managed" : "app_context",
                             .phase = initialize ? "initialize" : "start",
                             .updated_at_unix_ms = item.updated_at_unix_ms};
    switch (outcome) {
        case ModuleLifecycleResult::kSucceeded:
            result.status = CheckStatus::kOk;
            result.message = initialize ? "Recorded initialization succeeded." : "Recorded start succeeded.";
            break;
        case ModuleLifecycleResult::kFailed:
            result.status = CheckStatus::kWarning;
            result.message = initialize ? "Recorded initialization failed." : "Recorded start failed.";
            if (item.failure && item.failure->phase == phase && !item.failure->reason.empty()) {
                result.message += " Reason: " + item.failure->reason;
            }
            break;
        case ModuleLifecycleResult::kNotAttempted:
            result.message = "This lifecycle phase has not been attempted.";
            break;
        case ModuleLifecycleResult::kInProgress:
            result.message = "This lifecycle phase is in progress; no completed result is recorded.";
            break;
        case ModuleLifecycleResult::kNotApplicable:
            result.message = "App contexts have no managed Run() callback.";
            break;
        default:
            throw std::invalid_argument("Invalid lifecycle phase result for module '" + item.module_name + "'.");
    }
    return result;
}
} // namespace

std::vector<ModuleCheckResult> CheckModuleLifecycle(const std::vector<ModuleLifecycleStatus>& snapshot)
{
    auto sorted = snapshot;
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& left, const auto& right) { return left.module_name < right.module_name; });
    std::vector<ModuleCheckResult> results;
    results.reserve(sorted.size() * 2);
    for (size_t index = 0; index < sorted.size(); ++index) {
        const auto& item = sorted[index];
        Validate(item);
        if (index && item.module_name == sorted[index - 1].module_name) {
            throw std::invalid_argument("Duplicate lifecycle record for module '" + item.module_name + "'.");
        }
        results.push_back(CheckPhase(item, ModuleLifecyclePhase::kInitialize));
        results.push_back(CheckPhase(item, ModuleLifecyclePhase::kStart));
    }
    return results;
}
} // namespace ibmw::cli::doctor
