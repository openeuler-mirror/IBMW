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
#include "cpp/co/ibmw_context.h"
#include "cpp/co/async_scope.h"
#include "cpp/co/task.h"
#include "cpp/module_base.h"

namespace ibmw::examples::cpp::executor::executor_co_loop_module {
class ExecutorCoLoopModule : public ibmw::Module {
public:
    ExecutorCoLoopModule() = default;
    ~ExecutorCoLoopModule() override = default;
    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "ExecutorCoLoopModule"}; }
    bool Setup(ibmw::Runtime ibmw_ptr) override;
    bool Run() override;
    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }
    co::Task<void> MainLoop();

private:
    ibmw::Runtime core_;
    ibmw::executor::ExecutorHandle time_schedule_executor_;
    co::AsyncScope scope_;
    std::atomic_bool run_flag_ = true;
};
} // namespace ibmw::examples::cpp::executor::executor_co_loop_module
