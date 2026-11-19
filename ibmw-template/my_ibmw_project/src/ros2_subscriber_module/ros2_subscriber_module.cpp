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

// Include the transport-specific typesupport translation unit.
// This header is produced by the transport plugin
// and carries every dds/ros2/json-specific symbol referenced below
// (type aliases, ReceiverAccess<T>, subscriber free functions).
#include "ros2_subscriber_module/ros2_subscriber_module_typesupport.inc.cpp"

namespace my_project {

bool Ros2SubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    // Bind a stack-local ReceiverAccess<T> to the configured topic. The
    // message type comes from <name>_typesupport.inc.h, so this file never
    // names a transport-coupled type.
    auto subscriber = core_.GetTransport().GetSubscriber("ros2_topic");
    ibmw::transport::ReceiverAccess<IBMW_TS_RECEIVER_MSG_TYPE> access(subscriber);

    bool ret = access.OnMessage([this](const std::shared_ptr<const IBMW_TS_RECEIVER_MSG_TYPE>& msg) {
        // IBMW_PUBSUB_SUBSCRIBER_BODY_BEGIN
        // IBMW: user code begin (on_message_body)
        MW_INFO("Received ROS2: num={}, data_size={}, nested.num={}, nested.data='{}'", msg->num, msg->data.size(),
                msg->test_msg2.num, msg->test_msg2.data);
        // IBMW: user code end (on_message_body)
        // IBMW_PUBSUB_SUBSCRIBER_BODY_END
    });

    if (!ret) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError, "Subscribe failed!");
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
