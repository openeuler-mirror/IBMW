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

#include <cstdint>

#include <std_msgs/msg/u_int8_multi_array.hpp>

#include "ros2_types/util/ros2_cdr_serializer.h"

namespace ibmw::ros2 {

template <>
bool ROS2CdrSerializer::Serialize<std_msgs::msg::UInt8MultiArray>(const std_msgs::msg::UInt8MultiArray& msg,
                                                                  rtps_compat::SerializedPayload_t* payload);

template <>
uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::UInt8MultiArray& msg);

template <>
void ROS2CdrSerializer::SerializeMessage(eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::UInt8MultiArray& msg);

template <>
void ROS2CdrSerializer::DeserializeMessage(eprosima::fastcdr::Cdr& cdr, std_msgs::msg::UInt8MultiArray& msg);

} // namespace ibmw::ros2
