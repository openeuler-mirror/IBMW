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

#include "chn_subscriber_inline_module.h"
#include <memory>

#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::context::ChnSubscriberInlineModule {
bool ChnSubscriberInlineModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();
    try {
        auto cfgPath = ctx_ptr_->GetConfigFilePath();
        if (!cfgPath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(cfgPath));
            topic_name_ = cfgNode["topic"].as<std::string>();
        }

        subscriber_inline_ = ctx_ptr_->CreateSubscriber<ibmw::protocols::example::ExampleEventMsg>(
            topic_name_, [this](std::shared_ptr<const ibmw::protocols::example::ExampleEventMsg> msg) {
                if (ibmw::context::Running()) {
                    const std::string msgText = msg->msg();
                    const int32_t msgNum = msg->num();
                    MW_INFO("Received message: {} (num={})", msgText, msgNum);
                }
            });

        MW_INFO("ChnSubscriberInlineModule initialized on topic '{}'.", topic_name_);
    } catch (const std::exception& e) {
        MW_ERROR("ChnSubscriberInlineModule init failed: {}", e.what());
        return false;
    }

    return true;
}

bool ChnSubscriberInlineModule::Run()
{
    MW_INFO("ChnSubscriberInlineModule start succeeded.");
    return true;
}

void ChnSubscriberInlineModule::Stop()
{
    ctx_ptr_->StopRunning();
    MW_INFO("ChnSubscriberInlineModule shutdown succeeded.");
}

} // namespace ibmw::examples::cpp::context::ChnSubscriberInlineModule
