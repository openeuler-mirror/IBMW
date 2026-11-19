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

#pragma once

#include <atomic>
#include <thread>

#include "cpp/module_base.h"
#include "type_support/ros2/ros2_transport.h"
// IBMW_R1_EXEMPT_BEGIN
#include "dds_ext/ros2_style_api.h"
#include "dds_ext/dds_transport_driver.h"
// IBMW_R1_EXEMPT_END
#include "std_msgs/msg/string.hpp"

namespace ibmw::examples::loaned_message_demo {

class NonPlainPublisherModule : public ibmw::Module {
public:
    NonPlainPublisherModule() = default;
    ~NonPlainPublisherModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "NonPlainPublisherModule"}; }

    bool Setup(ibmw::Runtime core) override;
    ibmw::logger::LoggerRef GetLogger() const { return core_.GetLogger(); }
    bool Run() override;
    void Stop() override;

    void SetDdsDriver(ibmw::extensions::dds_extension::DdsTransportDriver* driver) { driver_ = driver; }

private:
    void PublishLoop();
    void PrintStatistics();

    ibmw::Runtime core_;
    ibmw::transport::SenderRef publisher_;
    ibmw::extensions::dds_extension::DdsTransportDriver* driver_ = nullptr;

    using StringPublisher = ibmw::extensions::dds_extension::Ros2StylePublisher<std_msgs::msg::String>;
    std::shared_ptr<StringPublisher> loaned_publisher_;

    std::thread publish_thread_;
    std::atomic<bool> running_{false};
    uint64_t publish_count_{0};
    uint64_t fallback_count_{0};
    uint64_t invalid_count_{0};
};

} // namespace ibmw::examples::loaned_message_demo
