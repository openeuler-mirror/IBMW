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

#include <atomic>
#include <future>

#include "cpp/module_base.h"

namespace ibmw::examples::cpp::parameter::parameter_module {

class ParameterModule : public ibmw::Module {
public:
    ParameterModule() = default;
    ~ParameterModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "ParameterModule"}; }

    bool Setup(ibmw::Runtime core) override;

    bool Run() override;

    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }

    void SetParameterLoop();
    void GetParameterLoop();

private:
    ibmw::Runtime core_;
    ibmw::executor::ExecutorHandle work_executor_;
    ibmw::parameter::ParamsRef parameter_handle_;

    std::atomic_bool run_flag_ = true;
    std::promise<void> set_loop_stop_sig_;
    std::promise<void> get_loop_stop_sig_;
};

} // namespace ibmw::examples::cpp::parameter::parameter_module
