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

#ifndef IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_CLIENT_RUNTIME_H_
#define IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_CLIENT_RUNTIME_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "cpp/action/client_runtime.h"
#include "fibonacci_action_common.h"

namespace ibmw::samples::ros2_action_fibonacci {

constexpr int8_t CLIENT_GOAL_STATUS_UNKNOWN = ibmw::action::kClientGoalStatusUnknown;

class FibonacciActionClientRuntime {
public:
    using Runtime = ibmw::action::ClientRuntime<std::vector<int32_t>>;
    using StatusSummary = Runtime::StatusSummary;

    static constexpr std::size_t OBSERVATION_CAP = Runtime::kObservationCap;

    struct FeedbackValidation {
        bool available = false;
        bool ok = true;
        std::vector<int32_t> sequence;
    };

    template <typename UuidT>
    void ResetActiveGoal(const UuidT& goalId)
    {
        runtime_.ResetActiveGoal(goalId);
    }

    template <typename UuidT>
    bool ObserveFeedback(const UuidT& goalId, const std::vector<int32_t>& sequence)
    {
        return runtime_.ObserveFeedback(goalId, sequence);
    }

    FeedbackValidation ValidateFeedbackPrefix(const std::vector<int32_t>& expected) const
    {
        FeedbackValidation validation;
        validation.available = runtime_.HasFeedback();
        validation.sequence = runtime_.LatestFeedback();
        if (!validation.available) {
            return validation;
        }
        validation.ok = validation.sequence.size() <= expected.size() &&
                        std::equal(validation.sequence.begin(), validation.sequence.end(), expected.begin());
        return validation;
    }

    template <typename StatusListT>
    void ObserveStatusList(const StatusListT& statusList)
    {
        runtime_.ObserveStatusList(statusList);
    }

    StatusSummary SummarizeTerminalStatus(int8_t terminalStatus) const
    {
        return runtime_.SummarizeTerminalStatus(terminalStatus);
    }

    static std::size_t SaturatingIncrement(std::size_t value, std::size_t increment)
    {
        return Runtime::SaturatingIncrement(value, increment);
    }

    static uint32_t StatusMaskBit(int8_t status) { return Runtime::StatusMaskBit(status); }

private:
    Runtime runtime_;
};

} // namespace ibmw::samples::ros2_action_fibonacci

#endif // IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_CLIENT_RUNTIME_H_
