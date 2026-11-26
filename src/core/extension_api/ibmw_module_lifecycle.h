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
#include <optional>
#include <string>

namespace ibmw::extension {

enum class ModuleLifecycleKind { kManaged, kAppContext };
enum class ModuleLifecyclePhase { kInitialize, kStart };
enum class ModuleLifecycleResult {
    kNotAttempted,
    kInProgress,
    kSucceeded,
    kFailed,
    kNotApplicable,
};

struct ModuleLifecycleFailure {
    ModuleLifecyclePhase phase = ModuleLifecyclePhase::kInitialize;
    std::string reason;

    bool operator==(const ModuleLifecycleFailure&) const = default;
};

// Observations of framework initialization/start attempts, not current business
// health. Results survive shutdown until the owning ModuleBus is destroyed.
struct ModuleLifecycleStatus {
    std::string module_name;
    std::string package_path;
    ModuleLifecycleKind kind = ModuleLifecycleKind::kManaged;
    // Initialization includes CoreAccess configuration and, for managed modules,
    // Setup(). App contexts have no Run() callback: start is kNotApplicable.
    ModuleLifecycleResult initialize = ModuleLifecycleResult::kNotAttempted;
    ModuleLifecycleResult start = ModuleLifecycleResult::kNotAttempted;
    std::optional<ModuleLifecycleFailure> failure;
    // Wall-clock timestamp of the last recorded transition, in Unix milliseconds.
    uint64_t updated_at_unix_ms = 0;

    bool operator==(const ModuleLifecycleStatus&) const = default;
};

} // namespace ibmw::extension
