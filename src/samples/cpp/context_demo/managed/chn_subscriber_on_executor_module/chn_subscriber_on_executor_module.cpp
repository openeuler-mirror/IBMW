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

#include "chn_subscriber_on_executor_module/chn_subscriber_on_executor_module.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::context::ChnSubscriberOnExecutorModule {

bool ChnSubscriberOnExecutorModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();
    try {
        auto cfgPath = ctx_ptr_->GetConfigFilePath();
        if (!cfgPath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(cfgPath));
            topic_name_ = cfgNode["topic"].as<std::string>();
            if (cfgNode["executor"]) {
                executor_name_ = cfgNode["executor"].as<std::string>();
            }
        }

        work_executor_ = ctx_ptr_->CreateExecutor(executor_name_);

        subscriber_on_executor_ = ctx_ptr_->CreateSubscriber<ibmw::protocols::example::ExampleEventMsg>(
            topic_name_, work_executor_, [this](std::shared_ptr<const ibmw::protocols::example::ExampleEventMsg> msg) {
                if (ibmw::context::Running()) {
                    const std::string msgText = msg->msg();
                    const int32_t msgNum = msg->num();
                    MW_INFO("Received message: {} (num={})", msgText, msgNum);
                }
            });

        MW_INFO("ChnSubscriberOnExecutorModule initialized on topic '{}' with executor '{}'.", topic_name_,
                executor_name_);
    } catch (const std::exception& e) {
        MW_ERROR("ChnSubscriberOnExecutorModule init failed: {}", e.what());
        return false;
    }

    return true;
}

bool ChnSubscriberOnExecutorModule::Run()
{
    MW_INFO("ChnSubscriberOnExecutorModule start succeeded.");
    return true;
}

void ChnSubscriberOnExecutorModule::Stop()
{
    ctx_ptr_->StopRunning();
    MW_INFO("ChnSubscriberOnExecutorModule shutdown succeeded.");
}

} // namespace ibmw::examples::cpp::context::ChnSubscriberOnExecutorModule
