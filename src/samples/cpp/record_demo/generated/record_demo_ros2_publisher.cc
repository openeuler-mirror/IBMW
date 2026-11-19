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

#include "generated/record_demo_publishers.h"

#include "example_ros2/msg/ros_test_msg.hpp"
#include "type_support/ros2/ros2_transport.h"

namespace ibmw::examples::cpp::record_demo::generated {

using RosTestMsg = example_ros2::msg::RosTestMsg;

bool Ros2Publisher::Initialize(ibmw::transport::SenderRef publisher)
{
    publisher_ = publisher;
    return ibmw::ros2::transport::RegisterSendType<RosTestMsg>(publisher_);
}

void Ros2Publisher::Publish(uint64_t sequence)
{
    RosTestMsg message;
    message.num = static_cast<int64_t>(sequence);
    message.data = {1, 2, 3, 4};
    message.test_msg2.num = 0;
    message.test_msg2.num2 = 0.0;
    message.test_msg2.data = 0;
    ibmw::ros2::transport::Send(publisher_, message);
}

} // namespace ibmw::examples::cpp::record_demo::generated
