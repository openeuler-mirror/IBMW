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

#ifndef IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_TRAITS_H_
#define IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_TRAITS_H_

#include <action_msgs/msg/goal_status_array.hpp>
#include <action_msgs/srv/cancel_goal.hpp>
#include <example_interfaces/action/fibonacci.hpp>
#include <unique_identifier_msgs/msg/uuid.hpp>

#include "cpp/action/action_traits.h"
#include "fibonacci_action_fastdds_typesupport.h"

namespace ibmw::action {

template <>
struct ActionTraits<example_interfaces::action::Fibonacci> {
    using Action = example_interfaces::action::Fibonacci;
    using Goal = Action::Goal;
    using Result = Action::Result;
    using Feedback = Action::Feedback;
    using SendGoalRequest = Action::Impl::SendGoalService::Request;
    using SendGoalResponse = Action::Impl::SendGoalService::Response;
    using GetResultRequest = Action::Impl::GetResultService::Request;
    using GetResultResponse = Action::Impl::GetResultService::Response;
    using FeedbackMessage = Action::Impl::FeedbackMessage;
    using GoalId = unique_identifier_msgs::msg::UUID;

    static constexpr const char* kActionTypeName = "example_interfaces/action/Fibonacci";

    static const GoalId& goal_id_of(const SendGoalRequest& request) { return request.goal_id; }
    static const GoalId& goal_id_of(const GetResultRequest& request) { return request.goal_id; }
    static const GoalId& feedback_goal_id(const FeedbackMessage& message) { return message.goal_id; }
};

} // namespace ibmw::action

#endif // IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_TRAITS_H_
