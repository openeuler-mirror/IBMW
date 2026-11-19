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

#include <memory>
#include <string>

#include "ros2_style_publisher.h"
#include "dds_transport_driver.h"

namespace ibmw::extensions::dds_extension {

/**
 * @brief Create a ROS2-style Publisher (factory function)
 * @param driver DDS Driver pointer
 * @param ddsTopicName DDS topic name (already converted)
 * @param config Zero-copy configuration
 */
template <typename MsgType>
Ros2StylePublisherPtr<MsgType> create_publisher(DdsTransportDriver* driver, const std::string& ddsTopicName,
                                                const ZeroCopyConfig& config = ZeroCopyConfig::Auto())
{
    if (driver == nullptr) {
        return nullptr;
    }

    auto* writer = driver->GetDataWriter(ddsTopicName);
    if (writer == nullptr) {
        return nullptr;
    }

    bool isPlain = driver->IsPlainType(ddsTopicName);

    return std::make_shared<Ros2StylePublisher<MsgType>>(writer, ddsTopicName, isPlain, config);
}

/**
 * @brief Create a ROS2-style Publisher (using Driver config)
 * @param driver DDS Driver pointer
 * @param ibmwTopic IBMW topic name (e.g. "point_topic")
 * @param msgType Message type name (e.g. "geometry_msgs/msg/Point")
 */
template <typename MsgType>
Ros2StylePublisherPtr<MsgType> create_publisher_with_driver_config(DdsTransportDriver* driver,
                                                                   const std::string& ibmwTopic,
                                                                   const std::string& msgType)
{
    if (driver == nullptr) {
        return nullptr;
    }

    // Convert IBMW topic to DDS topic name based on ros2_compatible_mode
    std::string ddsTopicName;
    const auto& options = driver->GetOptions();

    if (options.ros2_compatible) {
        if (msgType.find("geometry_msgs") == 0 || msgType.find("std_msgs") == 0 || msgType.find("sensor_msgs") == 0 ||
            msgType.find("nav_msgs") == 0 || msgType.find("tf2_msgs") == 0) {
            ddsTopicName = options.ros2_topic_prefix + "/" + ibmwTopic;
        } else {
            ddsTopicName = ibmwTopic;
        }
    } else {
        ddsTopicName = ibmwTopic;
    }

    const auto& config = driver->GetZeroCopyConfig(ddsTopicName);
    return create_publisher<MsgType>(driver, ddsTopicName, config);
}

namespace ros2 {

template <typename MsgType>
using Publisher = Ros2StylePublisher<MsgType>;

template <typename MsgType>
using PublisherPtr = Ros2StylePublisherPtr<MsgType>;

} // namespace ros2

} // namespace ibmw::extensions::dds_extension
