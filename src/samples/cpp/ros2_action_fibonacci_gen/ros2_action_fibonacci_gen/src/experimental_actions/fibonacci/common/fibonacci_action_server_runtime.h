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

#ifndef IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_SERVER_RUNTIME_H_
#define IBMW_SAMPLES_CPP_ROS2_ACTION_FIBONACCI_COMMON_FIBONACCI_ACTION_SERVER_RUNTIME_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "cpp/action/server_runtime.h"
#include "fibonacci_action_common.h"

namespace ibmw::samples::ros2_action_fibonacci {

constexpr int8_t GOAL_STATUS_UNKNOWN = ibmw::action::kGoalStatusUnknown;
constexpr int8_t GOAL_STATUS_ACCEPTED = ibmw::action::kGoalStatusAccepted;
constexpr int8_t GOAL_STATUS_EXECUTING = ibmw::action::kGoalStatusExecuting;
constexpr int8_t GOAL_STATUS_CANCELING = ibmw::action::kGoalStatusCanceling;
constexpr int8_t GOAL_STATUS_SUCCEEDED = ibmw::action::kGoalStatusSucceeded;
constexpr int8_t GOAL_STATUS_CANCELED = ibmw::action::kGoalStatusCanceled;
constexpr int8_t CANCEL_RETURN_NONE = ibmw::action::kCancelReturnNone;
constexpr int8_t CANCEL_RETURN_UNKNOWN_GOAL_ID = ibmw::action::kCancelReturnUnknownGoalId;

enum class GoalAcceptanceFailure {
    NONE,
    INVALID_ORDER,
    DUPLICATE_GOAL,
    CAPACITY_FULL,
};

struct FibonacciHook {
    using GoalInput = int32_t;
    using FeedbackPayload = std::vector<int32_t>;
    using ResultPayload = std::vector<int32_t>;

    struct ExecState {
        int32_t order = 0;
        std::vector<int32_t> sequence;
    };

    static bool ValidateGoal(const GoalInput& order) { return IsValidGoalOrder(order); }

    static ExecState InitState(const GoalInput& order)
    {
        ExecState state;
        state.order = order;
        state.sequence = {0};
        if (order > 1) {
            state.sequence.push_back(1);
        }
        return state;
    }

    static ibmw::action::TickOutcome Tick(ExecState& state)
    {
        if (static_cast<int32_t>(state.sequence.size()) >= state.order) {
            return ibmw::action::TickOutcome::kSucceeded;
        }
        const auto n = state.sequence.size();
        state.sequence.push_back(state.sequence[n - 1] + state.sequence[n - FIBONACCI_RECURRENCE_ORDER]);
        return ibmw::action::TickOutcome::kContinue;
    }

    static FeedbackPayload BuildFeedback(const ExecState& state) { return state.sequence; }
    static ResultPayload BuildResult(const ExecState& state) { return state.sequence; }
};

template <typename UuidT, typename TimeT, typename PendingResultT, typename ClockT = std::chrono::steady_clock>
class FibonacciActionServerRuntime {
public:
    using TimePoint = typename ClockT::time_point;

    struct AcceptGoalDecision {
        bool accepted = false;
        GoalAcceptanceFailure failure = GoalAcceptanceFailure::NONE;
        std::string key;
    };

    struct GetResultDecision {
        bool immediate = false;
        int8_t status = GOAL_STATUS_UNKNOWN;
        std::vector<int32_t> sequence;
        bool queueFull = false;
    };

    struct GoalInfoEntry {
        UuidT goalId;
        TimeT stamp;
    };

    struct CancelDecision {
        int8_t returnCode = CANCEL_RETURN_UNKNOWN_GOAL_ID;
        std::vector<GoalInfoEntry> goalsCanceling;
    };

    struct FeedbackSnapshot {
        UuidT goalId;
        std::vector<int32_t> sequence;
    };

    struct ExecutionTransition {
        bool found = false;
        bool terminal = false;
        int8_t finalStatus = GOAL_STATUS_UNKNOWN;
        std::vector<int32_t> finalSequence;
        std::vector<PendingResultT> pendingResults;
    };

    struct StatusEntry {
        UuidT goalId;
        TimeT stamp;
        int8_t status = GOAL_STATUS_UNKNOWN;
    };

    struct StatusSnapshot {
        std::vector<StatusEntry> statusList;
        std::vector<std::string> prunedKeys;
    };

    AcceptGoalDecision AcceptGoal(const UuidT& goalId, const TimeT& stamp, int32_t order)
    {
        const auto decision =
            runtime_.AcceptGoal(goalId, stamp, order, DEFAULT_MAX_CONCURRENT_GOALS, DEFAULT_MAX_RETAINED_GOALS);
        AcceptGoalDecision out;
        out.accepted = decision.accepted;
        out.failure = ToFibonacciFailure(decision.failure);
        out.key = decision.key;
        return out;
    }

    GetResultDecision GetResult(const UuidT& goalId, PendingResultT pendingResult,
                                std::size_t maxPendingResultsPerGoal = DEFAULT_MAX_PENDING_RESULTS_PER_GOAL)
    {
        const auto decision = runtime_.GetResult(goalId, std::move(pendingResult), maxPendingResultsPerGoal);
        GetResultDecision out;
        out.immediate = decision.immediate;
        out.status = decision.status;
        out.sequence = decision.result;
        out.queueFull = decision.queue_full;
        return out;
    }

    CancelDecision CancelGoal(const UuidT& goalId, const TimeT& stamp)
    {
        const auto decision = runtime_.CancelGoal(goalId, stamp);
        CancelDecision out;
        out.returnCode = decision.return_code;
        for (const auto& goal : decision.goals_canceling) {
            out.goalsCanceling.push_back(GoalInfoEntry{.goalId = goal.goal_id, .stamp = goal.stamp});
        }
        return out;
    }

    bool StartExecuting(const std::string& key) { return runtime_.StartExecuting(key); }

    ExecutionTransition AdvanceExecution(const std::string& key, TimePoint now)
    {
        const auto transition = runtime_.AdvanceExecution(key, now);
        ExecutionTransition out;
        out.found = transition.found;
        out.terminal = transition.terminal;
        out.finalStatus = transition.final_status;
        out.finalSequence = transition.final_result;
        out.pendingResults = std::move(transition.pending_results);
        return out;
    }

    std::optional<FeedbackSnapshot> SnapshotFeedback(const std::string& key) const
    {
        const auto snapshot = runtime_.SnapshotFeedback(key);
        if (!snapshot.has_value()) {
            return std::nullopt;
        }
        return FeedbackSnapshot{.goalId = snapshot->goal_id, .sequence = snapshot->feedback};
    }

    StatusSnapshot SnapshotStatusAndPrune(TimePoint now, std::chrono::seconds retention = std::chrono::seconds(60))
    {
        const auto snapshot = runtime_.SnapshotStatusAndPrune(now, retention);
        StatusSnapshot out;
        out.prunedKeys = snapshot.pruned_keys;
        for (const auto& entry : snapshot.status_list) {
            out.statusList.push_back(
                StatusEntry{.goalId = entry.goal_id, .stamp = entry.stamp, .status = entry.status});
        }
        return out;
    }

    void RequestStopAll() { runtime_.RequestStopAll(); }

    bool HasGoal(const UuidT& goalId) const { return runtime_.HasGoal(goalId); }

private:
    static GoalAcceptanceFailure ToFibonacciFailure(ibmw::action::GoalAcceptanceFailure failure)
    {
        switch (failure) {
            case ibmw::action::GoalAcceptanceFailure::kInvalidGoal:
                return GoalAcceptanceFailure::INVALID_ORDER;
            case ibmw::action::GoalAcceptanceFailure::kDuplicateGoal:
                return GoalAcceptanceFailure::DUPLICATE_GOAL;
            case ibmw::action::GoalAcceptanceFailure::kCapacityFull:
                return GoalAcceptanceFailure::CAPACITY_FULL;
            case ibmw::action::GoalAcceptanceFailure::kNone:
                return GoalAcceptanceFailure::NONE;
        }
        return GoalAcceptanceFailure::NONE;
    }

    ibmw::action::ServerRuntime<FibonacciHook, UuidT, TimeT, PendingResultT, ClockT> runtime_;
};

} // namespace ibmw::samples::ros2_action_fibonacci

#endif
