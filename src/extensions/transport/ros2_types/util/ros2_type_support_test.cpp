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

// API-035: the DDS max serialized size comes from the generated CDR bound,
// not from the in-memory struct size.

#include <gtest/gtest.h>

#include <geometry_msgs/msg/pose.hpp>
#include <rosidl_typesupport_fastrtps_cpp/message_type_support.h>
#include <rosidl_typesupport_fastrtps_cpp/message_type_support_decl.hpp>
#include <sensor_msgs/msg/region_of_interest.hpp>
#include <std_msgs/msg/string.hpp>

#include "type_support/ros2/ros2_type_support.h"

namespace ibmw::ros2 {
namespace {

template <typename T>
uint32_t TypeSize(const ROS2TypeSupport<T>& typeSupport)
{
#if IBMW_ROS2_HAS_MODERN_FASTDDS
    return typeSupport.max_serialized_type_size;
#else
    return typeSupport.m_typeSize;
#endif
}

template <typename T>
size_t GeneratedBound(char& boundsInfo)
{
    const auto* handle = rosidl_typesupport_fastrtps_cpp::get_message_type_support_handle<T>();
    const auto* callbacks = static_cast<const message_type_support_callbacks_t*>(handle->data);
    return callbacks->max_serialized_size(boundsInfo);
}

template <typename T>
void ExpectGeneratedBound(const T& maxValue)
{
    char boundsInfo = 0;
    const size_t bound = GeneratedBound<T>(boundsInfo);
    ASSERT_NE(boundsInfo, ROSIDL_TYPESUPPORT_FASTRTPS_UNBOUNDED_TYPE);

    ROS2TypeSupport<T> typeSupport("t");
    EXPECT_EQ(TypeSize(typeSupport), 4u + bound);

    rtps_compat::SerializedPayload_t payload(TypeSize(typeSupport));
    T copy = maxValue;
#if IBMW_ROS2_HAS_MODERN_FASTDDS
    ASSERT_TRUE(typeSupport.serialize(&copy, payload, eprosima::fastdds::dds::DEFAULT_DATA_REPRESENTATION));
#else
    ASSERT_TRUE(typeSupport.serialize(&copy, &payload));
#endif
    EXPECT_LE(payload.length, TypeSize(typeSupport));
}

TEST(Ros2TypeSupportTest, PlainTypesUseTheGeneratedCdrBound)
{
    geometry_msgs::msg::Pose pose;
    pose.position.x = 1;
    ExpectGeneratedBound(pose);

    // Padding makes sizeof (20) differ from the CDR size (17).
    sensor_msgs::msg::RegionOfInterest roi;
    roi.width = 0xffffffff;
    roi.do_rectify = true;
    ExpectGeneratedBound(roi);
}

// The DDS driver's plain loan path copies type_size - 4 bytes of the struct.
TEST(Ros2TypeSupportTest, PlainLoansKeepTheInMemorySize)
{
    ROS2TypeSupport<sensor_msgs::msg::RegionOfInterest> typeSupport("t", true);
    EXPECT_EQ(TypeSize(typeSupport), 4u + sizeof(sensor_msgs::msg::RegionOfInterest));
}

TEST(Ros2TypeSupportTest, UnboundedTypesUseTheDynamicDefault)
{
    ROS2TypeSupport<std_msgs::msg::String> typeSupport("t");
    EXPECT_EQ(TypeSize(typeSupport), ROS2TypeSupport<std_msgs::msg::String>::kDynamicSerializedTypeSize);
}

} // namespace
} // namespace ibmw::ros2
