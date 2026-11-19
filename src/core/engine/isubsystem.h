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

// ISubsystem — abstract base class for all IBMW engine subsystems.
//
// Consolidates the boilerplate shared by every subsystem:
//   • Lifecycle state machine (PreInit → Init → Start → Shutdown)
//   • Logger injection (SetLogger / GetLogger)
//   • Optional initialization-report generation
//
// Concrete subsystems inherit publicly and implement
// Initialize(YAML::Node) / Start() / Shutdown().

#pragma once

#include <atomic>
#include <list>
#include <memory>
#include <string>
#include <utility>

#include "base/log_util.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core {

class ISubsystem {
public:
    // Lifecycle state — identical across all subsystems.
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    ISubsystem() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}

    virtual ~ISubsystem() = default;

    ISubsystem(const ISubsystem&) = delete;
    ISubsystem& operator=(const ISubsystem&) = delete;

    // --- Lifecycle ------------------------------------------------------------

    // Implementations assign their effective options back to options_node.
    // YAML::Node shares storage with the caller's tree, so this fills in the
    // config that --dump_cfg writes out; it is not a dead store.
    virtual void Initialize(YAML::Node options_node) = 0;
    virtual void Start() = 0;
    virtual void Shutdown() = 0;

    // --- State query ----------------------------------------------------------

    State GetState() const { return state_.load(); }

    // --- Initialization report (optional) -------------------------------------

    virtual std::list<std::pair<std::string, std::string>> GenInitializationReport() const { return {}; }

    // --- Logger injection -----------------------------------------------------

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr) { logger_ptr_ = logger_ptr; }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

protected:
    std::atomic<State> state_{State::kPreInit};
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;
};

} // namespace ibmw::runtime::core
