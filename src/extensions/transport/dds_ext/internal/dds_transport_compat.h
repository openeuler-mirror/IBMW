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

// FastDDS 2.x / 3.x differences and the topic lookup shared by the DDS
// transport driver sources.

#include <sstream>
#include <string>
#include <unordered_map>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/topic/Topic.hpp>

#include "dds_ext/fastdds_compat.h"

// Compatibility for ReturnCode_t (FastDDS 3.x vs FastRTPS 2.x)
#if __has_include(<fastdds/dds/core/detail/DDSReturnCode.hpp>)
// FastDDS 3.x
namespace compat_dds = eprosima::fastdds::dds;
using compat_Duration_t = eprosima::fastdds::dds::Duration_t;
inline bool CompatWriteSuccess(const eprosima::fastdds::dds::ReturnCode_t& ret)
{
    return ret == eprosima::fastdds::dds::RETCODE_OK;
}
inline bool CompatWriteSuccess(bool ret)
{
    return ret;
}
inline std::string CompatWriteResultString(const eprosima::fastdds::dds::ReturnCode_t& ret)
{
    std::ostringstream oss;
    oss << ret;
    return oss.str();
}
inline std::string CompatWriteResultString(bool ret)
{
    return ret ? "true" : "false";
}
template <typename TypeSupportT>
inline bool CompatIsPlain(const TypeSupportT& type)
{
    return type->is_plain(eprosima::fastdds::dds::DEFAULT_DATA_REPRESENTATION);
}
template <typename TypeSupportT>
inline auto CompatTypeSize(const TypeSupportT& type)
{
    return type->max_serialized_type_size;
}
using compat_SerializedPayload_t = eprosima::fastdds::rtps::SerializedPayload_t;
#else
// FastRTPS 2.x (e.g., ROS2 Humble)
namespace compat_dds {
using ReturnCode_t = eprosima::fastrtps::types::ReturnCode_t;
constexpr auto RETCODE_OK = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
constexpr auto RETCODE_NO_DATA = eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA;
} // namespace compat_dds
template <typename TypeSupportT>
inline bool CompatIsPlain(const TypeSupportT& type)
{
    return type->is_plain();
}
template <typename TypeSupportT>
inline auto CompatTypeSize(const TypeSupportT& type)
{
    return type->m_typeSize;
}
using compat_SerializedPayload_t = eprosima::fastrtps::rtps::SerializedPayload_t;
using compat_Duration_t = eprosima::fastrtps::Duration_t;
inline bool CompatWriteSuccess(bool ret)
{
    return ret;
}
inline std::string CompatWriteResultString(bool ret)
{
    return ret ? "true" : "false";
}
inline bool CompatWriteSuccess(const compat_dds::ReturnCode_t& ret)
{
    return ret == compat_dds::RETCODE_OK;
}
inline std::string CompatWriteResultString(const compat_dds::ReturnCode_t& ret)
{
    return std::to_string(ret());
}
#endif

namespace ibmw::extensions::dds_extension {

inline eprosima::fastdds::dds::Topic* GetOrCreateTopic(
    eprosima::fastdds::dds::DomainParticipant* participant, const std::string& ddsTopicName,
    const std::string& typeName, std::unordered_map<std::string, eprosima::fastdds::dds::Topic*>& topicMap)
{
    auto it = topicMap.find(ddsTopicName);
    if (it != topicMap.end()) {
        return it->second;
    }

    // Check if already exists in participant
    auto* topicDesc = participant->lookup_topicdescription(ddsTopicName);
    if (topicDesc != nullptr) {
        auto* topic = dynamic_cast<eprosima::fastdds::dds::Topic*>(topicDesc);
        if (topic) {
            topicMap[ddsTopicName] = topic;
            return topic;
        }
        return nullptr;
    }

    // Create new topic
    auto* topic = participant->create_topic(ddsTopicName, typeName, eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);

    if (topic) {
        topicMap[ddsTopicName] = topic;
    }
    return topic;
}

} // namespace ibmw::extensions::dds_extension
