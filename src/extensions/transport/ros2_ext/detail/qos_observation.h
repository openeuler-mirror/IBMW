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

#include <string>
#include <rmw/qos_string_conversions.h>
#include <rmw/types.h>
#include "cpp/transport/topic_descriptor.h"

namespace ibmw::extensions::ros2_extension::detail {
inline std::string DescribeDuration(const rmw_time_t& duration)
{
    constexpr rmw_time_t infinite = RMW_DURATION_INFINITE;
    if (duration.sec == infinite.sec && duration.nsec == infinite.nsec) {
        return "infinite";
    }
    if (duration.sec == 0 && duration.nsec == 0) {
        return "default";
    }
    return std::to_string(duration.sec) + " s " + std::to_string(duration.nsec) + " ns";
}

inline ibmw::transport::QosDescriptor DescribeQos(const rmw_qos_profile_t& qos)
{
    ibmw::transport::QosDescriptor result;
    const auto add = [&result](const char* name, const char* value) {
        if (value) {
            result.policies[name] = value;
        }
    };
    add("reliability", rmw_qos_reliability_policy_to_str(qos.reliability));
    add("durability", rmw_qos_durability_policy_to_str(qos.durability));
    add("liveliness", rmw_qos_liveliness_policy_to_str(qos.liveliness));
    add("history", rmw_qos_history_policy_to_str(qos.history));
    result.policies["deadline"] = DescribeDuration(qos.deadline);
    result.policies["lifespan"] = DescribeDuration(qos.lifespan);
    result.policies["liveliness_lease_duration"] = DescribeDuration(qos.liveliness_lease_duration);
    if (qos.history == RMW_QOS_POLICY_HISTORY_KEEP_LAST) {
        result.policies["depth"] = std::to_string(qos.depth);
    }
    result.policies["avoid_ros_namespace_conventions"] = qos.avoid_ros_namespace_conventions ? "true" : "false";
    return result;
}

} // namespace ibmw::extensions::ros2_extension::detail
