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

#include <chrono>
#include <thread>

// Include the transport-specific typesupport translation unit.
// This header is produced by the transport plugin
// and carries every dds/ros2/json-specific symbol referenced below
// (type aliases, RegisterSendType<T>, publisher free functions).
#include "publisher_module/publisher_module_typesupport.inc.cpp"

namespace dds_native_demo {

bool PublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    // Bind the publisher handle of the configured topic. The type of
    // access_ comes from <name>_typesupport.inc.h, so this file never
    // names a transport-coupled type.
    auto publisher = core_.GetTransport().GetPublisher("hello_topic");
    access_.emplace(publisher);

    if (!(access_->RegisterSendType())) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError, "Register publish type failed!");
        return false;
    }

    MW_INFO("PublisherModule::Setup succeeded.");
    return true;
}

bool PublisherModule::Run()
{
    running_ = true;
    publish_thread_ = std::thread([this]() { PublishLoop(); });
    MW_INFO("PublisherModule::Run succeeded.");
    return true;
}

void PublisherModule::Stop()
{
    running_ = false;
    if (publish_thread_.joinable()) {
        publish_thread_.join();
    }
    MW_INFO("PublisherModule::Stop succeeded.");
}

void PublisherModule::PublishLoop()
{
    while (running_) {
        ibmw::examples::dds_native_demo::HelloMsg msg;
        // IBMW_PUBSUB_PUBLISHER_BODY_BEGIN
        // IBMW: user code begin (publish_body)
        msg_count_++;
        msg.id = msg_count_;
        msg.message = "hello";
        msg.timestamp =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        // IBMW: user code end (publish_body)
        // IBMW_PUBSUB_PUBLISHER_BODY_END

        // Plugin-injected publish statement (transport-neutral call
        // surface from the user's perspective).
        access_->Send(msg);

        MW_INFO("Published message #{}", msg_count_);

        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace dds_native_demo
