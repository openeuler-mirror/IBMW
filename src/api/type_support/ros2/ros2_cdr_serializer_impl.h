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

#include "base/ibmw_config.h"
#include "ros2_cdr_serializer.h"

// ROS2 message type headers (only message definitions, not TypeSupport)
//
// Enable std_msgs/String when the public ROS 2 message header is visible to
// this target. The old top-level allocator<void> probe can run before ROS 2
// include directories are available and incorrectly disable Humble String
// serialization even though the target itself can compile the header.
#if __has_include(<std_msgs/msg/string.hpp>)
#include <std_msgs/msg/string.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_STRING_HEADER 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_STRING_HEADER 0
#endif

#if __has_include(<std_msgs/msg/int32.hpp>)
#include <std_msgs/msg/int32.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_INT32 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_INT32 0
#endif

#if __has_include(<std_msgs/msg/int64.hpp>)
#include <std_msgs/msg/int64.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_INT64 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_INT64 0
#endif

#if __has_include(<std_msgs/msg/float32.hpp>)
#include <std_msgs/msg/float32.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT32 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT32 0
#endif

#if __has_include(<std_msgs/msg/float64.hpp>)
#include <std_msgs/msg/float64.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT64 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT64 0
#endif

#if __has_include(<std_msgs/msg/bool.hpp>)
#include <std_msgs/msg/bool.hpp>
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_BOOL 1
#else
#define IBMW_ROS2_TYPES_HAS_STD_MSGS_BOOL 0
#endif

#if __has_include(<geometry_msgs/msg/vector3.hpp>)
#include <geometry_msgs/msg/vector3.hpp>
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_VECTOR3 1
#else
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_VECTOR3 0
#endif

#if __has_include(<geometry_msgs/msg/point.hpp>)
#include <geometry_msgs/msg/point.hpp>
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POINT 1
#else
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POINT 0
#endif

#if __has_include(<geometry_msgs/msg/quaternion.hpp>)
#include <geometry_msgs/msg/quaternion.hpp>
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_QUATERNION 1
#else
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_QUATERNION 0
#endif

#if __has_include(<geometry_msgs/msg/pose.hpp>)
#include <geometry_msgs/msg/pose.hpp>
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POSE 1
#else
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POSE 0
#endif

#if __has_include(<geometry_msgs/msg/twist.hpp>)
#include <geometry_msgs/msg/twist.hpp>
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_TWIST 1
#else
#define IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_TWIST 0
#endif

namespace ibmw::ros2 {

// CDR wire sizes used by the fixed-size estimates below.
inline constexpr uint32_t CDR_ENCAPSULATION_SIZE = 4;
inline constexpr uint32_t CDR_LENGTH_PREFIX_SIZE = 4;
inline constexpr uint32_t CDR_INT32_SIZE = 4;
inline constexpr uint32_t CDR_INT64_SIZE = 8;
inline constexpr uint32_t CDR_FLOAT32_SIZE = 4;
inline constexpr uint32_t CDR_FLOAT64_SIZE = 8;
inline constexpr uint32_t CDR_BOOL_SIZE = 1;
inline constexpr uint32_t VECTOR3_FIELD_COUNT = 3;
inline constexpr uint32_t QUATERNION_FIELD_COUNT = 4;

// ============================================================================
// std_msgs::msg::String
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_STRING_HEADER
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::String& msg) {
  // encapsulation + string length + content + null, in size_t (API-034).
  constexpr size_t kOverhead = CDR_ENCAPSULATION_SIZE + CDR_LENGTH_PREFIX_SIZE + 1;
  if (msg.data.size() > std::numeric_limits<uint32_t>::max() - kOverhead) {
    throw std::length_error("std_msgs::msg::String exceeds the CDR payload size limit");
  }
  return static_cast<uint32_t>(kOverhead + msg.data.size());
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::String& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::String& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// std_msgs::msg::Int32
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_INT32
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::Int32& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_INT32_SIZE;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::Int32& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::Int32& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// std_msgs::msg::Int64
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_INT64
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::Int64& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_INT64_SIZE;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::Int64& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::Int64& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// std_msgs::msg::Float32
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT32
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::Float32& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_FLOAT32_SIZE;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::Float32& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::Float32& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// std_msgs::msg::Float64
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_FLOAT64
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::Float64& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_FLOAT64_SIZE;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::Float64& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::Float64& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// std_msgs::msg::Bool
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_STD_MSGS_BOOL
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const std_msgs::msg::Bool& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_BOOL_SIZE;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const std_msgs::msg::Bool& msg) {
  cdr << msg.data;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, std_msgs::msg::Bool& msg) {
  cdr >> msg.data;
}
#endif

// ============================================================================
// geometry_msgs::msg::Vector3
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_VECTOR3
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const geometry_msgs::msg::Vector3& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_FLOAT64_SIZE * VECTOR3_FIELD_COUNT;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const geometry_msgs::msg::Vector3& msg) {
  cdr << msg.x << msg.y << msg.z;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, geometry_msgs::msg::Vector3& msg) {
  cdr >> msg.x >> msg.y >> msg.z;
}
#endif

// ============================================================================
// geometry_msgs::msg::Point
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POINT
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const geometry_msgs::msg::Point& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_FLOAT64_SIZE * VECTOR3_FIELD_COUNT;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const geometry_msgs::msg::Point& msg) {
  cdr << msg.x << msg.y << msg.z;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, geometry_msgs::msg::Point& msg) {
  cdr >> msg.x >> msg.y >> msg.z;
}
#endif

// ============================================================================
// geometry_msgs::msg::Quaternion
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_QUATERNION
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const geometry_msgs::msg::Quaternion& /*msg*/) {
  return CDR_ENCAPSULATION_SIZE + CDR_FLOAT64_SIZE * QUATERNION_FIELD_COUNT;
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const geometry_msgs::msg::Quaternion& msg) {
  cdr << msg.x << msg.y << msg.z << msg.w;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, geometry_msgs::msg::Quaternion& msg) {
  cdr >> msg.x >> msg.y >> msg.z >> msg.w;
}
#endif

// ============================================================================
// geometry_msgs::msg::Pose
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_POSE
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const geometry_msgs::msg::Pose& /*msg*/) {
  // Point (3 doubles) followed by Quaternion (4 doubles).
  return CDR_ENCAPSULATION_SIZE +
         CDR_FLOAT64_SIZE * (VECTOR3_FIELD_COUNT + QUATERNION_FIELD_COUNT);
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const geometry_msgs::msg::Pose& msg) {
  cdr << msg.position.x << msg.position.y << msg.position.z;
  cdr << msg.orientation.x << msg.orientation.y << msg.orientation.z << msg.orientation.w;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, geometry_msgs::msg::Pose& msg) {
  cdr >> msg.position.x >> msg.position.y >> msg.position.z;
  cdr >> msg.orientation.x >> msg.orientation.y >> msg.orientation.z >> msg.orientation.w;
}
#endif

// ============================================================================
// geometry_msgs::msg::Twist
// ============================================================================

#if IBMW_ROS2_TYPES_HAS_GEOMETRY_MSGS_TWIST
template <>
inline uint32_t ROS2CdrSerializer::EstimateSize(const geometry_msgs::msg::Twist& /*msg*/) {
  // Linear and angular Vector3 (3 doubles each).
  return CDR_ENCAPSULATION_SIZE +
         CDR_FLOAT64_SIZE * (VECTOR3_FIELD_COUNT + VECTOR3_FIELD_COUNT);
}

template <>
inline void ROS2CdrSerializer::SerializeMessage(
    eprosima::fastcdr::Cdr& cdr, const geometry_msgs::msg::Twist& msg) {
  cdr << msg.linear.x << msg.linear.y << msg.linear.z;
  cdr << msg.angular.x << msg.angular.y << msg.angular.z;
}

template <>
inline void ROS2CdrSerializer::DeserializeMessage(
    eprosima::fastcdr::Cdr& cdr, geometry_msgs::msg::Twist& msg) {
  cdr >> msg.linear.x >> msg.linear.y >> msg.linear.z;
  cdr >> msg.angular.x >> msg.angular.y >> msg.angular.z;
}
#endif

}  // namespace ibmw::ros2
