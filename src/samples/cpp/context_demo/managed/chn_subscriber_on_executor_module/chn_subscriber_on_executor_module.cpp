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
        auto cfg_path = ctx_ptr_->GetConfigFilePath();
        if (!cfg_path.empty()) {
            YAML::Node cfg_node = YAML::LoadFile(std::string(cfg_path));
            topic_name_ = cfg_node["topic"].as<std::string>();
            if (cfg_node["executor"]) {
                executor_name_ = cfg_node["executor"].as<std::string>();
            }
        }

        work_executor_ = ctx_ptr_->CreateExecutor(executor_name_);

        subscriber_on_executor_ = ctx_ptr_->CreateSubscriber<ibmw::protocols::example::ExampleEventMsg>(
            topic_name_, work_executor_, [this](std::shared_ptr<const ibmw::protocols::example::ExampleEventMsg> msg) {
                if (ibmw::context::Running()) {
                    const std::string msg_text = msg->msg();
                    const int32_t msg_num = msg->num();
                    MW_INFO("Received message: {} (num={})", msg_text, msg_num);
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
