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

#ifndef IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_FASTDDS_HELPERS_H_
#define IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_FASTDDS_HELPERS_H_

#include "fibonacci_action_common.h"
#include "internal/ros2_action_dds/fastdds_wire_contract.h"

namespace ibmw::samples::ros2_action_fibonacci {

namespace action_rtps = ibmw::internal::ros2_action_dds::rtps_compat;

template <typename QosT>
void ApplyEndpointQosProfile(QosT& qos, const EndpointQosProfile& profile)
{
    ibmw::internal::ros2_action_dds::ApplyEndpointQosProfile(qos, profile);
}

inline void ApplyServiceEndpointQos(eprosima::fastdds::dds::DataReaderQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyServiceEndpointQos(qos);
}

inline void ApplyServiceEndpointQos(eprosima::fastdds::dds::DataWriterQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyServiceEndpointQos(qos);
}

inline void ApplyFeedbackEndpointQos(eprosima::fastdds::dds::DataReaderQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyFeedbackEndpointQos(qos);
}

inline void ApplyFeedbackEndpointQos(eprosima::fastdds::dds::DataWriterQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyFeedbackEndpointQos(qos);
}

inline void ApplyStatusEndpointQos(eprosima::fastdds::dds::DataReaderQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyStatusEndpointQos(qos);
}

inline void ApplyStatusEndpointQos(eprosima::fastdds::dds::DataWriterQos& qos)
{
    ibmw::internal::ros2_action_dds::ApplyStatusEndpointQos(qos);
}

inline action_rtps::WriteParams MakeServiceRequestWriteParams(const action_rtps::GUID_t& replyReaderGuid,
                                                              uint32_t sequence)
{
    return ibmw::internal::ros2_action_dds::MakeServiceRequestWriteParams(replyReaderGuid, sequence);
}

inline action_rtps::SampleIdentity MakeCanonicalServiceRequestIdentity(
    const eprosima::fastdds::dds::SampleInfo& sampleInfo)
{
    return ibmw::internal::ros2_action_dds::MakeCanonicalServiceRequestIdentity(sampleInfo);
}

inline action_rtps::WriteParams MakeServiceResponseWriteParams(
    const action_rtps::SampleIdentity& canonicalRequestIdentity)
{
    return ibmw::internal::ros2_action_dds::MakeServiceResponseWriteParams(canonicalRequestIdentity);
}

inline bool ServiceReplyMatchesRequest(const action_rtps::SampleIdentity& relatedSampleIdentity,
                                       const action_rtps::GUID_t& replyReaderGuid, uint32_t sequence)
{
    return ibmw::internal::ros2_action_dds::ServiceReplyMatchesRequest(relatedSampleIdentity, replyReaderGuid,
                                                                       sequence);
}

} // namespace ibmw::samples::ros2_action_fibonacci

#endif // IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_FASTDDS_HELPERS_H_
