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

#include "json_publisher_module/json_publisher_module.h"

#include <chrono>
#include <thread>

namespace my_project {

namespace {
// Grace period that lets the detached publish loop observe running_ == false.
constexpr std::chrono::milliseconds STOP_GRACE_PERIOD{100};
// The demo reading cycles through BASE + [0, RANGE) to show changing values.
constexpr double BASE_TEMPERATURE = 20.0;
constexpr uint32_t TEMPERATURE_RANGE = 10;
constexpr double BASE_HUMIDITY = 50.0;
constexpr uint32_t HUMIDITY_RANGE = 20;
} // namespace

bool JsonPublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    auto publisher = core_.GetTransport().GetPublisher("json_topic");

    // Construct SenderAccess — bundles publisher + type name.
    access_.emplace(publisher);

    if (!access_->RegisterSendType()) {
        MW_ERROR("Register JSON publish type failed!");
        return false;
    }

    MW_INFO("JsonPublisherModule::Setup succeeded.");
    return true;
}

bool JsonPublisherModule::Run()
{
    running_ = true;
    std::thread([this]() { PublishLoop(); }).detach();
    MW_INFO("JsonPublisherModule::Run succeeded.");
    return true;
}

void JsonPublisherModule::Stop()
{
    running_ = false;
    std::this_thread::sleep_for(STOP_GRACE_PERIOD);
    MW_INFO("JsonPublisherModule::Stop succeeded.");
}

void JsonPublisherModule::PublishLoop()
{
    while (running_) {
        SensorReading msg;
        msg.sensor_id = "sensor_01";
        msg.temperature = BASE_TEMPERATURE + static_cast<double>(msg_count_ % TEMPERATURE_RANGE);
        msg.humidity = BASE_HUMIDITY + static_cast<double>(msg_count_ % HUMIDITY_RANGE);
        msg.timestamp_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
        msg.extra_values = {1.1, 2.2, 3.3};

        // One-line typed send via SenderAccess
        access_->Send(msg);

        MW_INFO("Published JSON: sensor={}, temp={:.1f}, humidity={:.1f}, ts={}", msg.sensor_id, msg.temperature,
                msg.humidity, msg.timestamp_ms);

        ++msg_count_;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace my_project
