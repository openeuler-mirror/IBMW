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

#include "type_support/type_support_pkg_main.h"

#include "type_support/ros2/ros2_schema_support.h"
#include "type_support/ros2/ros2_type_support_factory.h"

#include "ibmw_msgs/msg/joint_command.hpp"
#include "ibmw_msgs/msg/joint_command_array.hpp"
#include "ibmw_msgs/msg/joint_state.hpp"
#include "ibmw_msgs/msg/joint_state_array.hpp"
#include "ibmw_msgs/msg/message_header.hpp"
#include "ibmw_msgs/msg/touch_sensor_state.hpp"
#include "ibmw_msgs/msg/touch_sensor_state_array.hpp"

static const ibmw_type_support_base_t* type_support_array[]{
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::MessageHeader>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::TouchSensorStateArray>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::TouchSensorState>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::JointStateArray>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::JointState>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::JointCommandArray>(),
    ibmw::GetRos2MessageTypeSupport<ibmw_msgs::msg::JointCommand>()};

static const ibmw_schema_support_base_t* schema_support_array[]{
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::MessageHeader>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::TouchSensorStateArray>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::TouchSensorState>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::JointStateArray>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::JointState>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::JointCommandArray>(),
    ibmw::ros2::GetRos2MessageSchemaSupport<ibmw_msgs::msg::JointCommand>()};

static const ibmw_schema_support_package_v1_t schema_support_package{
    .abi_version = IBMW_SCHEMA_SUPPORT_ABI_VERSION_V1,
    .struct_size = sizeof(ibmw_schema_support_package_v1_t),
    .entry_count = sizeof(schema_support_array) / sizeof(schema_support_array[0]),
    .entries = schema_support_array,
    .reserved = {}};

static const ibmw_type_support_package_v1_t type_support_package{
    .abi_version = IBMW_TYPE_SUPPORT_PACKAGE_ABI_VERSION_V2,
    .struct_size = sizeof(ibmw_type_support_package_v1_t),
    .entry_count = sizeof(type_support_array) / sizeof(type_support_array[0]),
    .entries = type_support_array,
    .schema_support = &schema_support_package,
    .reserved = {}};

extern "C" {

const ibmw_type_support_package_v1_t* IbmwDynlibGetTypeSupportPackageV1()
{
    return &type_support_package;
}
}
