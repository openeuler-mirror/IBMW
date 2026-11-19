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

#include "json_subscriber_module/json_subscriber_module.h"

#include "cpp/util/json_transport.h"
#include "json_custom_types.h"

namespace my_project {

bool JsonSubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    auto subscriber = core_.GetTransport().GetSubscriber("json_topic");

    // ReceiverAccess<T> wraps subscribe + type dispatch in one object.
    ibmw::transport::ReceiverAccess<SensorReading> access(subscriber);

    bool ret = access.OnMessage([this](const std::shared_ptr<const SensorReading>& msg) {
        MW_INFO("Received JSON: sensor={}, temp={:.1f}, humidity={:.1f}, ts={}", msg->sensor_id, msg->temperature,
                msg->humidity, msg->timestamp_ms);
    });

    if (!ret) {
        MW_ERROR("Subscribe to JSON type failed!");
        return false;
    }

    MW_INFO("JsonSubscriberModule::Setup succeeded.");
    return true;
}

bool JsonSubscriberModule::Run()
{
    MW_INFO("JsonSubscriberModule::Run succeeded.");
    return true;
}

void JsonSubscriberModule::Stop()
{
    MW_INFO("JsonSubscriberModule::Stop succeeded.");
}

} // namespace my_project
