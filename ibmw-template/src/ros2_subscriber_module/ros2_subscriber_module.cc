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

#include "ros2_subscriber_module/ros2_subscriber_module.h"

#include "example_ros2/msg/ros_test_msg.hpp"

namespace my_project {

using example_ros2::msg::RosTestMsg;

bool Ros2SubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    auto subscriber = core_.GetTransport().GetSubscriber("ros2_topic");

    // ReceiverAccess<T> wraps subscribe + type dispatch in one object.
    ibmw::transport::ReceiverAccess<RosTestMsg> access(subscriber);

    bool ret = access.OnMessage([this](const std::shared_ptr<const RosTestMsg>& msg) {
        MW_INFO("Received ROS2: num={}, data_size={}, nested.num={}, nested.data='{}'", msg->num, msg->data.size(),
                msg->test_msg2.num, msg->test_msg2.data);
    });

    if (!ret) {
        MW_ERROR("Subscribe to ROS2 type failed!");
        return false;
    }

    MW_INFO("Ros2SubscriberModule::Setup succeeded.");
    return true;
}

bool Ros2SubscriberModule::Run()
{
    MW_INFO("Ros2SubscriberModule::Run succeeded.");
    return true;
}

void Ros2SubscriberModule::Stop()
{
    MW_INFO("Ros2SubscriberModule::Stop succeeded.");
}

} // namespace my_project
