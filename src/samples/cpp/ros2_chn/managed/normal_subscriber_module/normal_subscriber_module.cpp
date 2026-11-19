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

#include "normal_subscriber_module/normal_subscriber_module.h"
#include "type_support/ros2/ros2_transport.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::ros2_chn::normal_subscriber_module {

bool NormalSubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    try {
        // Read cfg
        auto file_path = core_.GetConfigurator().GetConfigFilePath();
        if (!file_path.empty()) {
            YAML::Node cfg_node = YAML::LoadFile(std::string(file_path));
            topic_name_ = cfg_node["topic"].as<std::string>();
        }

        // Subscribe
        subscriber_ = core_.GetTransport().GetSubscriber(topic_name_);
        MW_REQUIRE(subscriber_, "Get subscriber for topic '{}' failed.", topic_name_);

        bool ret = ibmw::transport::OnMessage<example_ros2::msg::RosTestMsg>(
            subscriber_, std::bind(&NormalSubscriberModule::EventHandle, this, std::placeholders::_1));
        MW_REQUIRE(ret, "Subscribe failed.");

    } catch (const std::exception& e) {
        MW_ERROR("Init failed, {}", e.what());
        return false;
    }

    MW_INFO("Setup succeeded.");

    return true;
}

bool NormalSubscriberModule::Run()
{
    return true;
}

void NormalSubscriberModule::Stop() {}

void NormalSubscriberModule::EventHandle(const std::shared_ptr<const example_ros2::msg::RosTestMsg>& data)
{
    MW_INFO("Receive new ros event, data:\n{}", example_ros2::msg::to_yaml(*data));
}

} // namespace ibmw::examples::cpp::ros2_chn::normal_subscriber_module
