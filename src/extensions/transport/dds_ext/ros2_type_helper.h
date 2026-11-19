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

#include <algorithm>
#include <string>
#include <string_view>

namespace ibmw::extensions::dds_extension {

/**
 * @brief ROS2 type detection and conversion utilities
 */
class ROS2TypeHelper {
public:
    static constexpr std::string_view ROS2_TYPE_PREFIX = "ros2:";
    // Room for the "::dds_::" infix added by ConvertToDdsTypeName().
    static constexpr size_t DDS_TYPE_INFIX_LEN = 8;

    /**
     * @brief Detect if a message type is ROS2
     * @param msgType ibmw message type name (e.g., "ros2:std_msgs/msg/String")
     * @return true if it's a ROS2 type
     */
    static bool IsROS2Type(const std::string& msgType) { return msgType.find("ros2:") == 0; }

    /**
     * @brief Extract ROS2 type name from ibmw type name
     * @param msgType ibmw message type name (e.g., "ros2:std_msgs/msg/String")
     * @return ROS2 type name (e.g., "std_msgs/msg/String")
     */
    static std::string ExtractROS2TypeName(const std::string& msgType)
    {
        if (IsROS2Type(msgType)) {
            return msgType.substr(ROS2_TYPE_PREFIX.size()); // Remove "ros2:" prefix
        }
        return msgType;
    }

    /**
     * @brief Convert ROS2 type name to DDS type name
     * @param ros2Type ROS2 type name (e.g., "std_msgs/msg/String")
     * @return DDS type name (e.g., "std_msgs::msg::dds_::String_")
     */
    static std::string ConvertToDdsTypeName(const std::string& ros2Type)
    {
        const size_t lastSep = ros2Type.rfind('/');
        if (lastSep != std::string::npos) {
            std::string ddsType;
            ddsType.reserve(ros2Type.size() + DDS_TYPE_INFIX_LEN);
            for (size_t index = 0; index < lastSep; ++index) {
                if (ros2Type[index] == '/') {
                    ddsType += "::";
                } else {
                    ddsType += ros2Type[index];
                }
            }
            ddsType += "::dds_::";
            ddsType.append(ros2Type, lastSep + 1, std::string::npos);
            ddsType += '_';
            return ddsType;
        }
        return ros2Type;
    }

    /**
     * @brief Convert ROS2 topic name to DDS topic name
     * @param ros2Topic ROS2 topic name (e.g., "/chatter")
     * @param ros2TopicPrefix ROS2 topic prefix (e.g., "rt")
     * @return DDS topic name (e.g., "rt/chatter")
     */
    static std::string ConvertToDdsTopicName(const std::string& ros2Topic, const std::string& ros2TopicPrefix)
    {
        std::string ddsTopic = ros2Topic;

        // Remove leading slash
        if (!ddsTopic.empty() && ddsTopic[0] == '/') {
            ddsTopic = ddsTopic.substr(1);
        }

        // Add ROS2 prefix
        if (!ros2TopicPrefix.empty()) {
            return ros2TopicPrefix + "/" + ddsTopic;
        }

        return ddsTopic;
    }
};

} // namespace ibmw::extensions::dds_extension
