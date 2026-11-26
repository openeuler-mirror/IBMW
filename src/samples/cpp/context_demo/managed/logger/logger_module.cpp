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

#include "logger/logger_module.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::context::logger_module {

bool LoggerModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();

    // Get executor handle
    executor_ = ctx_ptr_->CreateExecutor("work_executor");

    return true;
}

bool LoggerModule::Run()
{
    executor_.Dispatch([this]() {
        ctx_ptr_->LetMe();

        std::string s = "abc";
        int n = 0;

        while (ibmw::context::Running()) {
            ++n;

            ibmw::context::Log().Trace("Test trace log, s = {}, n = {}.", s, n);
            ibmw::context::Log().Debug("Test debug log, s = {}, n = {}.", s, n);
            ibmw::context::Log().Info("Test info log, s = {}, n = {}.", s, n);
            ibmw::context::Log().Warn("Test warn log, s = {}, n = {}.", s, n);
            ibmw::context::Log().Error("Test error log, s = {}, n = {}.", s, n);
            ibmw::context::Log().Fatal("Test fatal log, s = {}, n = {}.", s, n);

            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    });

    ibmw::context::Log().Info("Run succeeded.");

    return true;
}

void LoggerModule::Stop()
{
    ctx_ptr_->StopRunning();
    ibmw::context::Log().Info("Stop succeeded.");
}

} // namespace ibmw::examples::cpp::context::logger_module
