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
#include <string>

#include "cpp/ibmw_sdk.h"
#include "example_event_dds_types.h"

namespace ibmw::examples::cpp::context::ChnSubscriberOnExecutorModule {

class ChnSubscriberOnExecutorModule : public ibmw::Module {
public:
    ChnSubscriberOnExecutorModule() = default;
    ~ChnSubscriberOnExecutorModule() override = default;

    ModuleDescriptor Info() const override
    {
        return ModuleDescriptor{.module_name = "ContextSubscriberOnExecutorModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    std::shared_ptr<ibmw::context::Context> ctx_ptr_;
    ibmw::context::res::Subscriber<ibmw::protocols::example::ExampleEventMsg> subscriber_on_executor_;

    ibmw::executor::ExecutorHandle work_executor_;

    std::string topic_name_;
    std::string executor_name_ = "work_executor";
};

} // namespace ibmw::examples::cpp::context::ChnSubscriberOnExecutorModule
