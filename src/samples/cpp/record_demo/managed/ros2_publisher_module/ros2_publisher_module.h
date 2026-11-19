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
#include "generated/record_demo_publishers.h"

namespace ibmw::examples::cpp::record_demo::ros2_publisher_module {

class Ros2PublisherModule final : public ibmw::Module {
public:
    Ros2PublisherModule() = default;
    ~Ros2PublisherModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "Ros2PublisherModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    void PublishLoop();

    ibmw::Runtime core_;
    generated::Ros2Publisher publisher_;
    std::string topic_name_ = "record_demo_ros2_topic";
    double transport_frq_ = 1.0;
    std::atomic_bool running_{false};
    std::thread worker_;
    uint64_t sequence_ = 0;
};

} // namespace ibmw::examples::cpp::record_demo::ros2_publisher_module
