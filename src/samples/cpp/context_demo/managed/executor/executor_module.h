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
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>

#include "cpp/context/context.h"
#include "cpp/executor/executor.h"
#include "cpp/logger/logger.h"
#include "cpp/module_base.h"

namespace ibmw::examples::cpp::context::executor_module {

class ExecutorModule : public ibmw::Module {
public:
    ExecutorModule() = default;
    ~ExecutorModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "ContextExecutorModule"}; }

    bool Setup(ibmw::Runtime core) override;

    bool Run() override;

    void Stop() override;

private:
    void TimeScheduleDemo();

private:
    std::shared_ptr<ibmw::context::Context> ctx_ptr_;

    ibmw::executor::ExecutorHandle time_schedule_executor_;

    std::atomic_uint32_t loop_count_{0};

    // True while a timer callback is pending. Stop() waits for the callback to
    // observe !Running() and clear it instead of sleeping.
    std::mutex chain_mutex_;
    std::condition_variable chain_cv_;
    bool chain_pending_ = false;
};

} // namespace ibmw::examples::cpp::context::executor_module
