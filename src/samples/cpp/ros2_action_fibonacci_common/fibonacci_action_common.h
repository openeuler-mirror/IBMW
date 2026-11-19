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

#ifndef IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_COMMON_H_
#define IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_COMMON_H_

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "internal/ros2_action_dds/action_wire_contract.h"

namespace ibmw::samples::ros2_action_fibonacci {

constexpr int32_t kMaxFibonacciOrder = 47;
constexpr std::size_t kDefaultMaxConcurrentGoals = 4;
constexpr std::size_t kDefaultMaxRetainedGoals = 32;
constexpr std::size_t kDefaultMaxPendingResultsPerGoal = 16;
constexpr uint32_t kMaxDomainId = 232;
// Each Fibonacci term is the sum of the previous two; that many seed terms (0, 1).
inline constexpr int32_t FIBONACCI_RECURRENCE_ORDER = 2;

using EndpointNames = ibmw::internal::ros2_action_dds::EndpointNames;
using EndpointQosProfile = ibmw::internal::ros2_action_dds::EndpointQosProfile;

inline std::string StripOneLeadingSlash(std::string name)
{
    return ibmw::internal::ros2_action_dds::StripOneLeadingSlash(std::move(name));
}

inline EndpointNames MakeEndpointNames(const std::string& action_name)
{
    return ibmw::internal::ros2_action_dds::MakeEndpointNames(action_name);
}

inline EndpointQosProfile ServiceQosProfile()
{
    return ibmw::internal::ros2_action_dds::ServiceQosProfile();
}

inline EndpointQosProfile FeedbackQosProfile()
{
    return ibmw::internal::ros2_action_dds::FeedbackQosProfile();
}

inline EndpointQosProfile StatusQosProfile()
{
    return ibmw::internal::ros2_action_dds::StatusQosProfile();
}

// Parses the whole of `text` as a base-10 integer in [min_value, max_value].
template <typename T>
bool ParseInteger(const char* text, T min_value, T max_value, T& out)
{
    if (text == nullptr || *text == '\0') {
        return false;
    }
    const char* end = text + std::strlen(text);
    T value{};
    const auto [ptr, ec] = std::from_chars(text, end, value);
    if (ec != std::errc() || ptr != end || value < min_value || value > max_value) {
        return false;
    }
    out = value;
    return true;
}

inline std::vector<int32_t> BuildFibonacciSequence(int32_t order)
{
    std::vector<int32_t> sequence;
    if (order <= 0) {
        return sequence;
    }
    sequence.reserve(static_cast<std::size_t>(order));
    sequence.push_back(0);
    if (order > 1) {
        sequence.push_back(1);
    }
    for (int32_t index = FIBONACCI_RECURRENCE_ORDER; index < order; ++index) {
        sequence.push_back(sequence[static_cast<std::size_t>(index - 1)] +
                           sequence[static_cast<std::size_t>(index - FIBONACCI_RECURRENCE_ORDER)]);
    }
    return sequence;
}

inline std::string JoinSequence(const std::vector<int32_t>& sequence)
{
    std::ostringstream oss;
    oss << "[";
    for (std::size_t i = 0; i < sequence.size(); ++i) {
        if (i != 0U) {
            oss << ", ";
        }
        oss << sequence[i];
    }
    oss << "]";
    return oss.str();
}

inline bool IsValidGoalOrder(int32_t order)
{
    return order > 0 && order <= kMaxFibonacciOrder;
}

inline bool CanAcceptGoal(std::size_t active_goals, std::size_t retained_goals,
                          std::size_t max_active = kDefaultMaxConcurrentGoals,
                          std::size_t max_retained = kDefaultMaxRetainedGoals)
{
    return active_goals < max_active && retained_goals < max_retained;
}

template <typename UuidT>
bool IsZeroUuid(const UuidT& uuid)
{
    return ibmw::internal::ros2_action_dds::IsZeroUuid(uuid);
}

template <typename UuidT>
std::string UuidToString(const UuidT& uuid)
{
    return ibmw::internal::ros2_action_dds::UuidToString(uuid);
}

template <typename UuidT, typename TimeT>
bool IsCancelAllActiveRequest(const UuidT& goal_id, const TimeT& stamp)
{
    return ibmw::internal::ros2_action_dds::IsCancelAllActiveRequest(goal_id, stamp);
}

template <typename ClockT = std::chrono::steady_clock>
bool ResultRetentionExpired(typename ClockT::time_point terminal_time, typename ClockT::time_point now,
                            std::chrono::seconds retention)
{
    return ibmw::internal::ros2_action_dds::ResultRetentionExpired<ClockT>(terminal_time, now, retention);
}

} // namespace ibmw::samples::ros2_action_fibonacci

#endif // IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_COMMON_H_
