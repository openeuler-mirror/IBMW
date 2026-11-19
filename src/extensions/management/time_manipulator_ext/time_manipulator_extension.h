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

#include <memory>

#include "engine/extension/extension_base.h"
#include "time_manipulator_ext/service.h"

namespace ibmw::extensions::time_manipulator_extension {

class TimeManipulatorExtension : public ExtensionBase {
public:
    struct Options {
        std::string service_name;
    };

public:
    TimeManipulatorExtension();
    ~TimeManipulatorExtension() override = default;

    std::string_view Name() const noexcept override { return "time_manipulator_extension"; }

    bool OnInit(runtime::core::Engine* core_ptr) override;
    void OnShutdown() override;

private:
    void RegisterTimeManipulatorExecutor();
    void RegisterRpcService();

private:
    Options options_;

    std::unique_ptr<TimeManipulatorServiceImpl> service_ptr_;
};

} // namespace ibmw::extensions::time_manipulator_extension
