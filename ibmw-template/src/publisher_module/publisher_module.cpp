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

#include "publisher_module/publisher_module.h"
#include "example_event_dds_types.h"

#include <chrono>
#include <thread>

using ibmw::protocols::example::ExampleEventMsg;

namespace my_project {

namespace {
// Grace period that lets the detached publish loop observe running_ == false.
constexpr std::chrono::milliseconds STOP_GRACE_PERIOD{100};
} // namespace

bool PublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    auto publisher = core_.GetTransport().GetPublisher("example_topic");

    // Construct SenderAccess — bundles publisher + type name.
    access_.emplace(publisher);

    if (!access_->RegisterSendType()) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError, "Register publish type failed!");
        return false;
    }

    MW_INFO("PublisherModule::Setup succeeded.");
    return true;
}

bool PublisherModule::Run()
{
    running_ = true;
    std::thread([this]() { PublishLoop(); }).detach();
    MW_INFO("PublisherModule::Run succeeded.");
    return true;
}

void PublisherModule::Stop()
{
    running_ = false;
    std::this_thread::sleep_for(STOP_GRACE_PERIOD);
    MW_INFO("PublisherModule::Stop succeeded.");
}

void PublisherModule::PublishLoop()
{
    while (running_) {
        ExampleEventMsg msg;
        msg.msg("Hello from IBMW template!");
        msg.num(static_cast<int32_t>(msg_count_++));

        // One-line typed send via SenderAccess
        access_->Send(msg);

        MW_INFO("Published: msg='{}', num={}", msg.msg(), msg.num());

        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace my_project
