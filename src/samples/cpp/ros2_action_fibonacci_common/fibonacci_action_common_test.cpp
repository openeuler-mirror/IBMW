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

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fibonacci_action_client_runtime.h"
#include "fibonacci_action_common.h"
#include "fibonacci_action_fastdds_helpers.h"
#include "fibonacci_action_server_runtime.h"
#include "internal/ros2_action_dds/action_client_observer.h"
#include "internal/ros2_action_dds/action_goal_ledger.h"

namespace ibmw::samples::ros2_action_fibonacci {
namespace {

// Size of a goal UUID; MakeUuid sets its last byte.
constexpr std::size_t UUID_BYTES = 16;

struct TestUuid {
    std::array<uint8_t, UUID_BYTES> uuid{};
};

struct TestTime {
    int32_t sec = 0;
    uint32_t nanosec = 0;
};

struct TestGoalInfo {
    TestUuid goal_id;
};

struct TestStatus {
    TestGoalInfo goal_info;
    int8_t status = CLIENT_GOAL_STATUS_UNKNOWN;
};

using TestClock = std::chrono::steady_clock;
using TestLedger = ibmw::internal::ros2_action_dds::ActionGoalLedger<TestUuid, TestTime, int, TestClock>;
using TestObserver = ibmw::internal::ros2_action_dds::ActionClientObserver<std::string>;
using TestRuntime = FibonacciActionServerRuntime<TestUuid, TestTime, int, TestClock>;
using TestClientRuntime = FibonacciActionClientRuntime;

TestUuid MakeUuid(uint8_t value)
{
    TestUuid uuid;
    uuid.uuid[UUID_BYTES - 1] = value;
    return uuid;
}

template <typename StatusSnapshotT>
const typename std::decay_t<decltype(std::declval<StatusSnapshotT>().status_list)>::value_type* FindStatus(
    const StatusSnapshotT& snapshot, const TestUuid& goalId)
{
    const auto key = UuidToString(goalId);
    for (const auto& status : snapshot.status_list) {
        if (UuidToString(status.goal_id) == key) {
            return &status;
        }
    }
    return nullptr;
}

template <typename StatusSnapshotT>
const typename std::decay_t<decltype(std::declval<StatusSnapshotT>().statusList)>::value_type* FindStatus(
    const StatusSnapshotT& snapshot, const TestUuid& goalId)
{
    const auto key = UuidToString(goalId);
    for (const auto& status : snapshot.statusList) {
        if (UuidToString(status.goalId) == key) {
            return &status;
        }
    }
    return nullptr;
}

TEST(FibonacciActionCommon, BuildsEndpointNamesWithRos2Prefixes)
{
    const auto names = MakeEndpointNames("/fibonacci");
    EXPECT_EQ(names.send_goal_request, "rq/fibonacci/_action/send_goalRequest");
    EXPECT_EQ(names.send_goal_reply, "rr/fibonacci/_action/send_goalReply");
    EXPECT_EQ(names.get_result_request, "rq/fibonacci/_action/get_resultRequest");
    EXPECT_EQ(names.get_result_reply, "rr/fibonacci/_action/get_resultReply");
    EXPECT_EQ(names.cancel_goal_request, "rq/fibonacci/_action/cancel_goalRequest");
    EXPECT_EQ(names.cancel_goal_reply, "rr/fibonacci/_action/cancel_goalReply");
    EXPECT_EQ(names.feedback, "rt/fibonacci/_action/feedback");
    EXPECT_EQ(names.status, "rt/fibonacci/_action/status");
}

TEST(FibonacciActionCommon, QosProfilesMatchHumbleFastddsContract)
{
    EXPECT_EQ(ServiceQosProfile().history_depth, 10);
    EXPECT_TRUE(ServiceQosProfile().reliable);
    EXPECT_FALSE(ServiceQosProfile().transient_local);
    EXPECT_EQ(FeedbackQosProfile().history_depth, 10);
    EXPECT_TRUE(FeedbackQosProfile().reliable);
    EXPECT_FALSE(FeedbackQosProfile().transient_local);
    EXPECT_EQ(StatusQosProfile().history_depth, 1);
    EXPECT_TRUE(StatusQosProfile().reliable);
    EXPECT_TRUE(StatusQosProfile().transient_local);
}

TEST(FibonacciActionCommon, AppliesFastddsQosProfiles)
{
    eprosima::fastdds::dds::DataReaderQos serviceReaderQos;
    ApplyServiceEndpointQos(serviceReaderQos);
    EXPECT_EQ(serviceReaderQos.reliability().kind, eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS);
    EXPECT_EQ(serviceReaderQos.durability().kind, eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS);
    EXPECT_EQ(serviceReaderQos.history().kind, eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS);
    EXPECT_EQ(serviceReaderQos.history().depth, 10);
    EXPECT_EQ(serviceReaderQos.data_sharing().kind(), eprosima::fastdds::dds::OFF);

    eprosima::fastdds::dds::DataWriterQos feedbackWriterQos;
    ApplyFeedbackEndpointQos(feedbackWriterQos);
    EXPECT_EQ(feedbackWriterQos.reliability().kind, eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS);
    EXPECT_EQ(feedbackWriterQos.durability().kind, eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS);
    EXPECT_EQ(feedbackWriterQos.history().kind, eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS);
    EXPECT_EQ(feedbackWriterQos.history().depth, 10);
    EXPECT_EQ(feedbackWriterQos.data_sharing().kind(), eprosima::fastdds::dds::OFF);

    eprosima::fastdds::dds::DataReaderQos statusReaderQos;
    ApplyStatusEndpointQos(statusReaderQos);
    EXPECT_EQ(statusReaderQos.reliability().kind, eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS);
    EXPECT_EQ(statusReaderQos.durability().kind, eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS);
    EXPECT_EQ(statusReaderQos.history().kind, eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS);
    EXPECT_EQ(statusReaderQos.history().depth, 1);
    EXPECT_EQ(statusReaderQos.data_sharing().kind(), eprosima::fastdds::dds::OFF);
}

TEST(FibonacciActionCommon, BuildsServiceRequestWriteParamsWithReplyReaderIdentity)
{
    eprosima::fastrtps::rtps::GUID_t replyReaderGuid;
    replyReaderGuid.guidPrefix.value[0] = 0x42;
    replyReaderGuid.entityId.value[3] = 0x07;

    const auto params = MakeServiceRequestWriteParams(replyReaderGuid, 17);
    const auto& relatedId = params.related_sample_identity();
    EXPECT_EQ(relatedId.writer_guid(), replyReaderGuid);
    EXPECT_EQ(relatedId.sequence_number().high, 0);
    EXPECT_EQ(relatedId.sequence_number().low, 17);
}

TEST(FibonacciActionCommon, CanonicalizesServiceRequestIdentityWithRelatedWriterGuid)
{
    eprosima::fastdds::dds::SampleInfo sampleInfo;
    sampleInfo.sample_identity.writer_guid().guidPrefix.value[0] = 0x01;
    sampleInfo.sample_identity.writer_guid().entityId.value[3] = 0x02;
    sampleInfo.sample_identity.sequence_number(eprosima::fastrtps::rtps::SequenceNumber_t(0, 31));
    sampleInfo.related_sample_identity.writer_guid().guidPrefix.value[0] = 0x03;
    sampleInfo.related_sample_identity.writer_guid().entityId.value[3] = 0x04;

    const auto identity = MakeCanonicalServiceRequestIdentity(sampleInfo);
    EXPECT_EQ(identity.writer_guid(), sampleInfo.related_sample_identity.writer_guid());
    EXPECT_EQ(identity.sequence_number().low, 31);
}

TEST(FibonacciActionCommon, KeepsSampleWriterGuidWhenRelatedWriterGuidIsUnknown)
{
    eprosima::fastdds::dds::SampleInfo sampleInfo;
    sampleInfo.sample_identity.writer_guid().guidPrefix.value[0] = 0x05;
    sampleInfo.sample_identity.writer_guid().entityId.value[3] = 0x06;
    sampleInfo.sample_identity.sequence_number(eprosima::fastrtps::rtps::SequenceNumber_t(0, 41));
    sampleInfo.related_sample_identity.writer_guid() = eprosima::fastrtps::rtps::GUID_t::unknown();

    const auto identity = MakeCanonicalServiceRequestIdentity(sampleInfo);
    EXPECT_EQ(identity.writer_guid(), sampleInfo.sample_identity.writer_guid());
    EXPECT_EQ(identity.sequence_number().low, 41);
}

TEST(FibonacciActionCommon, BuildsServiceResponseWriteParamsFromCanonicalRequestIdentity)
{
    eprosima::fastrtps::rtps::SampleIdentity requestIdentity;
    requestIdentity.writer_guid().guidPrefix.value[0] = 0x09;
    requestIdentity.writer_guid().entityId.value[3] = 0x0A;
    requestIdentity.sequence_number(eprosima::fastrtps::rtps::SequenceNumber_t(0, 53));

    const auto params = MakeServiceResponseWriteParams(requestIdentity);
    EXPECT_EQ(params.related_sample_identity().writer_guid(), requestIdentity.writer_guid());
    EXPECT_EQ(params.related_sample_identity().sequence_number().low, 53);
}

TEST(FibonacciActionCommon, MatchesServiceRepliesByGuidAndSequence)
{
    eprosima::fastrtps::rtps::GUID_t replyReaderGuid;
    replyReaderGuid.guidPrefix.value[0] = 0x0B;
    replyReaderGuid.entityId.value[3] = 0x0C;
    eprosima::fastrtps::rtps::SampleIdentity relatedId;
    relatedId.writer_guid() = replyReaderGuid;
    relatedId.sequence_number(eprosima::fastrtps::rtps::SequenceNumber_t(0, 67));

    EXPECT_TRUE(ServiceReplyMatchesRequest(relatedId, replyReaderGuid, 67));

    auto wrongGuid = replyReaderGuid;
    wrongGuid.guidPrefix.value[0] = 0x0D;
    EXPECT_FALSE(ServiceReplyMatchesRequest(relatedId, wrongGuid, 67));
    EXPECT_FALSE(ServiceReplyMatchesRequest(relatedId, replyReaderGuid, 68));
}

TEST(FibonacciActionCommon, BuildsBoundedFibonacciSequence)
{
    EXPECT_TRUE(BuildFibonacciSequence(0).empty());
    EXPECT_EQ(BuildFibonacciSequence(1), std::vector<int32_t>({0}));
    EXPECT_EQ(BuildFibonacciSequence(8), std::vector<int32_t>({0, 1, 1, 2, 3, 5, 8, 13}));
    EXPECT_EQ(BuildFibonacciSequence(47).back(), 1836311903);
}

TEST(FibonacciActionCommon, ValidatesGoalCapacity)
{
    EXPECT_TRUE(IsValidGoalOrder(1));
    EXPECT_TRUE(IsValidGoalOrder(MAX_FIBONACCI_ORDER));
    EXPECT_FALSE(IsValidGoalOrder(0));
    EXPECT_FALSE(IsValidGoalOrder(MAX_FIBONACCI_ORDER + 1));
    EXPECT_TRUE(CanAcceptGoal(3, 31));
    EXPECT_FALSE(CanAcceptGoal(4, 31));
    EXPECT_FALSE(CanAcceptGoal(3, 32));
}

TEST(FibonacciActionCommon, DetectsCancelAllAndSpecificGoalRequests)
{
    TestUuid zero;
    TestTime zeroTime;
    EXPECT_TRUE(IsZeroUuid(zero));
    EXPECT_TRUE(IsCancelAllActiveRequest(zero, zeroTime));

    TestUuid specific;
    specific.uuid[3] = 7;
    EXPECT_FALSE(IsZeroUuid(specific));
    EXPECT_FALSE(IsCancelAllActiveRequest(specific, zeroTime));
    EXPECT_EQ(UuidToString(specific).size(), specific.uuid.size());

    TestTime nonZeroTime{.sec = 1, .nanosec = 0};
    EXPECT_FALSE(IsCancelAllActiveRequest(zero, nonZeroTime));
}

TEST(FibonacciActionCommon, AppliesDeterministicResultRetentionWindow)
{
    using Clock = std::chrono::steady_clock;
    const auto terminalTime = Clock::time_point{} + std::chrono::seconds(10);
    EXPECT_FALSE(
        ResultRetentionExpired<Clock>(terminalTime, terminalTime + std::chrono::seconds(60), std::chrono::seconds(60)));
    EXPECT_TRUE(
        ResultRetentionExpired<Clock>(terminalTime, terminalTime + std::chrono::seconds(61), std::chrono::seconds(60)));
}

TEST(ActionGoalLedger, TracksGenericAcceptanceGetResultAndTerminalRetention)
{
    TestLedger ledger;
    const TestTime stamp{.sec = 1, .nanosec = 2};
    const auto now = TestClock::time_point{} + std::chrono::seconds(10);

    const auto first = ledger.AcceptGoal(MakeUuid(61), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    ASSERT_TRUE(first.accepted);
    EXPECT_EQ(first.code, ibmw::internal::ros2_action_dds::ActionGoalAcceptCode::kAccepted);
    EXPECT_TRUE(ledger.HasGoal(MakeUuid(61)));

    const auto duplicate = ledger.AcceptGoal(MakeUuid(61), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    EXPECT_FALSE(duplicate.accepted);
    EXPECT_EQ(duplicate.code, ibmw::internal::ros2_action_dds::ActionGoalAcceptCode::kDuplicateGoal);

    const auto overActiveCapacity = ledger.AcceptGoal(MakeUuid(62), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    EXPECT_FALSE(overActiveCapacity.accepted);
    EXPECT_EQ(overActiveCapacity.code, ibmw::internal::ros2_action_dds::ActionGoalAcceptCode::kCapacityFull);

    const auto pending = ledger.GetResult(MakeUuid(61), 42, DEFAULT_MAX_PENDING_RESULTS_PER_GOAL);
    EXPECT_FALSE(pending.immediate);
    EXPECT_EQ(pending.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kDeferred);
    ASSERT_TRUE(ledger.SetExecuting(first.key, GOAL_STATUS_EXECUTING));

    const auto terminal = ledger.MarkTerminal(first.key, GOAL_STATUS_SUCCEEDED, now);
    ASSERT_TRUE(terminal.found);
    EXPECT_EQ(terminal.final_status, GOAL_STATUS_SUCCEEDED);
    ASSERT_EQ(terminal.pending_results.size(), 1U);
    EXPECT_EQ(terminal.pending_results[0], 42);

    const auto immediate = ledger.GetResult(MakeUuid(61), 43, DEFAULT_MAX_PENDING_RESULTS_PER_GOAL);
    EXPECT_TRUE(immediate.immediate);
    EXPECT_EQ(immediate.status, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(immediate.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kImmediateTerminal);

    const auto retained = ledger.SnapshotStatusAndPrune(now + std::chrono::seconds(60), std::chrono::seconds(60));
    EXPECT_TRUE(retained.pruned_keys.empty());
    ASSERT_EQ(retained.status_list.size(), 1U);
    EXPECT_EQ(retained.status_list[0].status, GOAL_STATUS_SUCCEEDED);

    const auto pruned = ledger.SnapshotStatusAndPrune(now + std::chrono::seconds(61), std::chrono::seconds(60));
    EXPECT_EQ(pruned.pruned_keys, std::vector<std::string>({first.key}));
    EXPECT_TRUE(pruned.status_list.empty());
    EXPECT_FALSE(ledger.HasGoal(MakeUuid(61)));

    const auto afterPrune = ledger.AcceptGoal(MakeUuid(62), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    EXPECT_TRUE(afterPrune.accepted);
}

TEST(ActionGoalLedger, BoundsPendingResultsPerGoalAndKeepsQueuedOrder)
{
    TestLedger ledger;
    const TestTime stamp{.sec = 1, .nanosec = 2};
    const auto now = TestClock::time_point{} + std::chrono::seconds(10);
    const auto accepted = ledger.AcceptGoal(MakeUuid(63), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    ASSERT_TRUE(accepted.accepted);

    const auto first = ledger.GetResult(MakeUuid(63), 10, 2);
    EXPECT_FALSE(first.immediate);
    EXPECT_EQ(first.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kDeferred);
    const auto second = ledger.GetResult(MakeUuid(63), 20, 2);
    EXPECT_FALSE(second.immediate);
    EXPECT_EQ(second.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kDeferred);

    const auto overCap = ledger.GetResult(MakeUuid(63), 30, 2);
    EXPECT_TRUE(overCap.immediate);
    EXPECT_EQ(overCap.status, GOAL_STATUS_UNKNOWN);
    EXPECT_EQ(overCap.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kPendingQueueFull);

    const auto terminal = ledger.MarkTerminal(accepted.key, GOAL_STATUS_SUCCEEDED, now);
    ASSERT_TRUE(terminal.found);
    EXPECT_EQ(terminal.final_status, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(terminal.pending_results, std::vector<int>({10, 20}));
}

TEST(ActionGoalLedger, KeepsUnknownAndTerminalGetResultImmediateWithoutEnqueue)
{
    TestLedger ledger;
    const TestTime stamp{.sec = 1, .nanosec = 2};
    const auto now = TestClock::time_point{} + std::chrono::seconds(10);

    const auto unknown = ledger.GetResult(MakeUuid(64), 10, 0);
    EXPECT_TRUE(unknown.immediate);
    EXPECT_EQ(unknown.status, GOAL_STATUS_UNKNOWN);
    EXPECT_EQ(unknown.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kImmediateUnknown);

    const auto accepted = ledger.AcceptGoal(MakeUuid(65), stamp, GOAL_STATUS_ACCEPTED, 1, 2);
    ASSERT_TRUE(accepted.accepted);
    const auto terminal = ledger.MarkTerminal(accepted.key, GOAL_STATUS_SUCCEEDED, now);
    ASSERT_TRUE(terminal.found);
    EXPECT_TRUE(terminal.pending_results.empty());

    const auto immediate = ledger.GetResult(MakeUuid(65), 20, 0);
    EXPECT_TRUE(immediate.immediate);
    EXPECT_EQ(immediate.status, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(immediate.code, ibmw::internal::ros2_action_dds::ActionGetResultCode::kImmediateTerminal);

    const auto repeatedTerminal = ledger.MarkTerminal(accepted.key, GOAL_STATUS_SUCCEEDED, now);
    ASSERT_TRUE(repeatedTerminal.found);
    EXPECT_TRUE(repeatedTerminal.pending_results.empty());
}

TEST(ActionGoalLedger, MatchesSpecificCancelAllStopAllAndGoalInfoQueries)
{
    TestLedger ledger;
    const TestTime stamp{.sec = 3, .nanosec = 4};
    const auto first = ledger.AcceptGoal(MakeUuid(71), stamp, GOAL_STATUS_ACCEPTED, 4, 32);
    const auto second = ledger.AcceptGoal(MakeUuid(72), stamp, GOAL_STATUS_ACCEPTED, 4, 32);
    ASSERT_TRUE(first.accepted);
    ASSERT_TRUE(second.accepted);

    const auto goalInfo = ledger.GoalInfoForKey(first.key);
    ASSERT_TRUE(goalInfo.has_value());
    EXPECT_EQ(UuidToString(goalInfo->goal_id), UuidToString(MakeUuid(71)));
    EXPECT_EQ(goalInfo->stamp.sec, stamp.sec);

    const auto unknownSpecific = ledger.CancelGoal(MakeUuid(73), stamp, GOAL_STATUS_CANCELING, CANCEL_RETURN_NONE,
                                                   CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_EQ(unknownSpecific.return_code, CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_TRUE(unknownSpecific.goals_canceling.empty());

    const auto specific = ledger.CancelGoal(MakeUuid(71), TestTime{}, GOAL_STATUS_CANCELING, CANCEL_RETURN_NONE,
                                            CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_EQ(specific.return_code, CANCEL_RETURN_NONE);
    ASSERT_EQ(specific.goals_canceling.size(), 1U);
    EXPECT_EQ(UuidToString(specific.goals_canceling[0].goal_id), UuidToString(MakeUuid(71)));
    EXPECT_TRUE(ledger.IsCancelRequested(first.key));

    auto status = ledger.SnapshotStatusAndPrune(TestClock::time_point{}, std::chrono::seconds(60));
    const auto* firstStatus = FindStatus(status, MakeUuid(71));
    ASSERT_NE(firstStatus, nullptr);
    EXPECT_EQ(firstStatus->status, GOAL_STATUS_CANCELING);

    ASSERT_TRUE(
        ledger.MarkTerminal(first.key, GOAL_STATUS_CANCELED, TestClock::time_point{} + std::chrono::seconds(1)).found);

    const auto cancelAll = ledger.CancelGoal(TestUuid{}, TestTime{}, GOAL_STATUS_CANCELING, CANCEL_RETURN_NONE,
                                             CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_EQ(cancelAll.return_code, CANCEL_RETURN_NONE);
    ASSERT_EQ(cancelAll.goals_canceling.size(), 1U);
    EXPECT_EQ(UuidToString(cancelAll.goals_canceling[0].goal_id), UuidToString(MakeUuid(72)));

    TestLedger stopAllLedger;
    const auto stopGoal = stopAllLedger.AcceptGoal(MakeUuid(74), stamp, GOAL_STATUS_ACCEPTED, 4, 32);
    ASSERT_TRUE(stopGoal.accepted);
    stopAllLedger.RequestStopAll();
    EXPECT_TRUE(stopAllLedger.IsCancelRequested(stopGoal.key));

    TestLedger emptyLedger;
    const auto emptyCancelAll = emptyLedger.CancelGoal(TestUuid{}, TestTime{}, GOAL_STATUS_CANCELING,
                                                       CANCEL_RETURN_NONE, CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_EQ(emptyCancelAll.return_code, CANCEL_RETURN_NONE);
    EXPECT_TRUE(emptyCancelAll.goals_canceling.empty());
}

TEST(ActionClientObserver, FiltersActiveGoalAndCapturesLatestGenericFeedback)
{
    TestObserver observer;
    observer.ResetActiveGoal(MakeUuid(81));

    EXPECT_FALSE(observer.ObserveFeedback(MakeUuid(82), std::string("ignored")));
    EXPECT_FALSE(observer.HasFeedback());
    EXPECT_TRUE(observer.LatestFeedback().empty());

    EXPECT_TRUE(observer.ObserveFeedback(MakeUuid(81), std::string("first")));
    EXPECT_TRUE(observer.HasFeedback());
    EXPECT_EQ(observer.LatestFeedback(), "first");

    EXPECT_TRUE(observer.ObserveFeedback(MakeUuid(81), std::string("latest")));
    EXPECT_EQ(observer.LatestFeedback(), "latest");
}

TEST(ActionClientObserver, ObservesMatchingStatusCountersMaskAndTerminalSummary)
{
    TestObserver observer;
    observer.ResetActiveGoal(MakeUuid(83));

    observer.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(84)}, .status = 2}}));
    auto missing = observer.SummarizeTerminalStatus(4);
    EXPECT_FALSE(missing.available);
    EXPECT_EQ(missing.observed_arrays, 1U);
    EXPECT_EQ(missing.matched_statuses, 0U);

    observer.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(83)}, .status = 2},
                                 TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(83)}, .status = 4}}));
    const auto summary = observer.SummarizeTerminalStatus(4);
    EXPECT_TRUE(summary.available);
    EXPECT_EQ(summary.observed_arrays, 2U);
    EXPECT_EQ(summary.matched_statuses, 2U);
    EXPECT_EQ(summary.latest_status, 4);
    EXPECT_TRUE(summary.saw_terminal);
    EXPECT_NE(summary.observed_status_mask & TestObserver::StatusMaskBit(2), 0U);
    EXPECT_NE(summary.observed_status_mask & TestObserver::StatusMaskBit(4), 0U);
}

TEST(ActionClientObserver, ResetClearsObservationAndCountersSaturate)
{
    EXPECT_EQ(TestObserver::SaturatingIncrement(TestObserver::kObservationCap - 1, 10), TestObserver::kObservationCap);
    EXPECT_EQ(TestObserver::SaturatingIncrement(TestObserver::kObservationCap, 1), TestObserver::kObservationCap);
    EXPECT_EQ(TestObserver::StatusMaskBit(-1), 0U);
    EXPECT_EQ(TestObserver::StatusMaskBit(32), 0U);

    TestObserver observer;
    observer.ResetActiveGoal(MakeUuid(85));
    ASSERT_TRUE(observer.ObserveFeedback(MakeUuid(85), std::string("old")));
    observer.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(85)}, .status = 4}}));

    observer.ResetActiveGoal(MakeUuid(86));
    EXPECT_FALSE(observer.HasFeedback());
    EXPECT_TRUE(observer.LatestFeedback().empty());
    auto resetSummary = observer.SummarizeTerminalStatus(4);
    EXPECT_FALSE(resetSummary.available);
    EXPECT_EQ(resetSummary.observed_arrays, 0U);
    EXPECT_EQ(resetSummary.matched_statuses, 0U);
    EXPECT_FALSE(observer.ObserveFeedback(MakeUuid(85), std::string("stale")));

    for (std::size_t i = 0; i < TestObserver::kObservationCap + 5; ++i) {
        observer.ObserveStatusList(
            std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(86)}, .status = 32}}));
    }
    const auto saturated = observer.SummarizeTerminalStatus(32);
    EXPECT_TRUE(saturated.available);
    EXPECT_EQ(saturated.observed_arrays, TestObserver::kObservationCap);
    EXPECT_EQ(saturated.matched_statuses, TestObserver::kObservationCap);
    EXPECT_EQ(saturated.latest_status, 32);
    EXPECT_EQ(saturated.observed_status_mask, 0U);
    EXPECT_FALSE(saturated.saw_terminal);
}

TEST(FibonacciActionServerRuntime, AcceptsValidGoalsAndRejectsInvalidDuplicateAndActiveCapacity)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 10, .nanosec = 20};

    const auto invalidLow = runtime.AcceptGoal(MakeUuid(1), stamp, 0);
    EXPECT_FALSE(invalidLow.accepted);
    EXPECT_EQ(invalidLow.failure, GoalAcceptanceFailure::INVALID_ORDER);

    const auto invalidHigh = runtime.AcceptGoal(MakeUuid(2), stamp, MAX_FIBONACCI_ORDER + 1);
    EXPECT_FALSE(invalidHigh.accepted);
    EXPECT_EQ(invalidHigh.failure, GoalAcceptanceFailure::INVALID_ORDER);

    const auto first = runtime.AcceptGoal(MakeUuid(3), stamp, 8);
    EXPECT_TRUE(first.accepted);
    EXPECT_EQ(first.failure, GoalAcceptanceFailure::NONE);

    const auto duplicate = runtime.AcceptGoal(MakeUuid(3), stamp, 8);
    EXPECT_FALSE(duplicate.accepted);
    EXPECT_EQ(duplicate.failure, GoalAcceptanceFailure::DUPLICATE_GOAL);

    EXPECT_TRUE(runtime.AcceptGoal(MakeUuid(4), stamp, 8).accepted);
    EXPECT_TRUE(runtime.AcceptGoal(MakeUuid(5), stamp, 8).accepted);
    EXPECT_TRUE(runtime.AcceptGoal(MakeUuid(6), stamp, 8).accepted);

    const auto overActiveCapacity = runtime.AcceptGoal(MakeUuid(7), stamp, 8);
    EXPECT_FALSE(overActiveCapacity.accepted);
    EXPECT_EQ(overActiveCapacity.failure, GoalAcceptanceFailure::CAPACITY_FULL);
}

TEST(FibonacciActionServerRuntime, EnforcesRetainedCapacityAcrossTerminalGoals)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 1, .nanosec = 0};
    const auto now = TestClock::time_point{} + std::chrono::seconds(5);

    for (uint8_t index = 1; index <= DEFAULT_MAX_RETAINED_GOALS; ++index) {
        const auto goalId = MakeUuid(index);
        const auto accepted = runtime.AcceptGoal(goalId, stamp, 1);
        ASSERT_TRUE(accepted.accepted) << static_cast<int>(index);
        ASSERT_TRUE(runtime.StartExecuting(accepted.key));
        const auto transition = runtime.AdvanceExecution(accepted.key, now);
        ASSERT_TRUE(transition.terminal);
        ASSERT_EQ(transition.finalStatus, GOAL_STATUS_SUCCEEDED);
    }

    const auto overRetainedCapacity = runtime.AcceptGoal(MakeUuid(99), stamp, 1);
    EXPECT_FALSE(overRetainedCapacity.accepted);
    EXPECT_EQ(overRetainedCapacity.failure, GoalAcceptanceFailure::CAPACITY_FULL);
}

TEST(FibonacciActionServerRuntime, DefersGetResultUntilTerminalAndThenReturnsImmediateResult)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 1, .nanosec = 2};
    const auto accepted = runtime.AcceptGoal(MakeUuid(8), stamp, 1);
    ASSERT_TRUE(accepted.accepted);

    const auto pending = runtime.GetResult(MakeUuid(8), 42);
    EXPECT_FALSE(pending.immediate);
    ASSERT_TRUE(runtime.StartExecuting(accepted.key));

    const auto transition = runtime.AdvanceExecution(accepted.key, TestClock::time_point{} + std::chrono::seconds(10));
    ASSERT_TRUE(transition.terminal);
    EXPECT_EQ(transition.finalStatus, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(transition.finalSequence, std::vector<int32_t>({0}));
    ASSERT_EQ(transition.pendingResults.size(), 1U);
    EXPECT_EQ(transition.pendingResults[0], 42);

    const auto immediate = runtime.GetResult(MakeUuid(8), 43);
    EXPECT_TRUE(immediate.immediate);
    EXPECT_EQ(immediate.status, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(immediate.sequence, std::vector<int32_t>({0}));

    const auto unknown = runtime.GetResult(MakeUuid(9), 44);
    EXPECT_TRUE(unknown.immediate);
    EXPECT_EQ(unknown.status, GOAL_STATUS_UNKNOWN);
    EXPECT_TRUE(unknown.sequence.empty());
}

TEST(FibonacciActionServerRuntime, BoundsPendingResultQueueAndRejectsNewestOverCap)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 1, .nanosec = 2};
    const auto accepted = runtime.AcceptGoal(MakeUuid(14), stamp, 1);
    ASSERT_TRUE(accepted.accepted);

    const auto first = runtime.GetResult(MakeUuid(14), 100, 2);
    EXPECT_FALSE(first.immediate);
    EXPECT_FALSE(first.queueFull);
    const auto second = runtime.GetResult(MakeUuid(14), 200, 2);
    EXPECT_FALSE(second.immediate);
    EXPECT_FALSE(second.queueFull);

    const auto overCap = runtime.GetResult(MakeUuid(14), 300, 2);
    EXPECT_TRUE(overCap.immediate);
    EXPECT_EQ(overCap.status, GOAL_STATUS_UNKNOWN);
    EXPECT_TRUE(overCap.sequence.empty());
    EXPECT_TRUE(overCap.queueFull);

    ASSERT_TRUE(runtime.StartExecuting(accepted.key));
    const auto transition = runtime.AdvanceExecution(accepted.key, TestClock::time_point{} + std::chrono::seconds(10));
    ASSERT_TRUE(transition.terminal);
    EXPECT_EQ(transition.pendingResults, std::vector<int>({100, 200}));
}

TEST(FibonacciActionServerRuntime, KeepsUnknownAndTerminalGetResultImmediateWithoutQueueing)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 1, .nanosec = 2};

    const auto unknown = runtime.GetResult(MakeUuid(15), 100, 0);
    EXPECT_TRUE(unknown.immediate);
    EXPECT_EQ(unknown.status, GOAL_STATUS_UNKNOWN);
    EXPECT_TRUE(unknown.sequence.empty());
    EXPECT_FALSE(unknown.queueFull);

    const auto accepted = runtime.AcceptGoal(MakeUuid(16), stamp, 1);
    ASSERT_TRUE(accepted.accepted);
    ASSERT_TRUE(runtime.StartExecuting(accepted.key));
    const auto terminal = runtime.AdvanceExecution(accepted.key, TestClock::time_point{} + std::chrono::seconds(10));
    ASSERT_TRUE(terminal.terminal);
    EXPECT_TRUE(terminal.pendingResults.empty());

    const auto immediate = runtime.GetResult(MakeUuid(16), 200, 0);
    EXPECT_TRUE(immediate.immediate);
    EXPECT_EQ(immediate.status, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(immediate.sequence, std::vector<int32_t>({0}));
    EXPECT_FALSE(immediate.queueFull);
}

TEST(FibonacciActionServerRuntime, CancelsSpecificGoalsAllGoalsAndIgnoresTerminalGoals)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 3, .nanosec = 4};
    const auto first = runtime.AcceptGoal(MakeUuid(10), stamp, 5);
    const auto second = runtime.AcceptGoal(MakeUuid(11), stamp, 5);
    ASSERT_TRUE(first.accepted);
    ASSERT_TRUE(second.accepted);

    const auto unknownSpecific = runtime.CancelGoal(MakeUuid(12), stamp);
    EXPECT_EQ(unknownSpecific.returnCode, CANCEL_RETURN_UNKNOWN_GOAL_ID);
    EXPECT_TRUE(unknownSpecific.goalsCanceling.empty());

    const auto specific = runtime.CancelGoal(MakeUuid(10), TestTime{});
    EXPECT_EQ(specific.returnCode, CANCEL_RETURN_NONE);
    ASSERT_EQ(specific.goalsCanceling.size(), 1U);
    EXPECT_EQ(UuidToString(specific.goalsCanceling[0].goalId), UuidToString(MakeUuid(10)));

    auto status = runtime.SnapshotStatusAndPrune(TestClock::time_point{});
    const auto* firstStatus = FindStatus(status, MakeUuid(10));
    ASSERT_NE(firstStatus, nullptr);
    EXPECT_EQ(firstStatus->status, GOAL_STATUS_CANCELING);

    ASSERT_TRUE(runtime.StartExecuting(first.key));
    const auto canceled = runtime.AdvanceExecution(first.key, TestClock::time_point{} + std::chrono::seconds(1));
    ASSERT_TRUE(canceled.terminal);
    EXPECT_EQ(canceled.finalStatus, GOAL_STATUS_CANCELED);

    const auto cancelAll = runtime.CancelGoal(TestUuid{}, TestTime{});
    EXPECT_EQ(cancelAll.returnCode, CANCEL_RETURN_NONE);
    ASSERT_EQ(cancelAll.goalsCanceling.size(), 1U);
    EXPECT_EQ(UuidToString(cancelAll.goalsCanceling[0].goalId), UuidToString(MakeUuid(11)));

    TestRuntime emptyRuntime;
    const auto emptyCancelAll = emptyRuntime.CancelGoal(TestUuid{}, TestTime{});
    EXPECT_EQ(emptyCancelAll.returnCode, CANCEL_RETURN_NONE);
    EXPECT_TRUE(emptyCancelAll.goalsCanceling.empty());
}

TEST(FibonacciActionServerRuntime, AdvancesExecutionFeedbackStatusAndStrictRetention)
{
    TestRuntime runtime;
    const TestTime stamp{.sec = 5, .nanosec = 6};
    const auto accepted = runtime.AcceptGoal(MakeUuid(13), stamp, 3);
    ASSERT_TRUE(accepted.accepted);
    ASSERT_TRUE(runtime.StartExecuting(accepted.key));

    auto feedback = runtime.SnapshotFeedback(accepted.key);
    ASSERT_TRUE(feedback.has_value());
    EXPECT_EQ(feedback->sequence, std::vector<int32_t>({0, 1}));

    const auto nonTerminal = runtime.AdvanceExecution(accepted.key, TestClock::time_point{} + std::chrono::seconds(10));
    EXPECT_TRUE(nonTerminal.found);
    EXPECT_FALSE(nonTerminal.terminal);
    feedback = runtime.SnapshotFeedback(accepted.key);
    ASSERT_TRUE(feedback.has_value());
    EXPECT_EQ(feedback->sequence, std::vector<int32_t>({0, 1, 1}));

    const auto terminalTime = TestClock::time_point{} + std::chrono::seconds(20);
    const auto terminal = runtime.AdvanceExecution(accepted.key, terminalTime);
    ASSERT_TRUE(terminal.terminal);
    EXPECT_EQ(terminal.finalStatus, GOAL_STATUS_SUCCEEDED);
    EXPECT_EQ(terminal.finalSequence, std::vector<int32_t>({0, 1, 1}));

    auto retained = runtime.SnapshotStatusAndPrune(terminalTime + std::chrono::seconds(60));
    EXPECT_TRUE(retained.prunedKeys.empty());
    ASSERT_EQ(retained.statusList.size(), 1U);
    EXPECT_EQ(retained.statusList[0].status, GOAL_STATUS_SUCCEEDED);

    auto pruned = runtime.SnapshotStatusAndPrune(terminalTime + std::chrono::seconds(61));
    EXPECT_EQ(pruned.prunedKeys, std::vector<std::string>({accepted.key}));
    EXPECT_TRUE(pruned.statusList.empty());
    EXPECT_FALSE(runtime.SnapshotFeedback(accepted.key).has_value());
}

TEST(FibonacciActionClientRuntime, ObservesMatchingFeedbackAndValidatesExpectedPrefix)
{
    TestClientRuntime runtime;
    runtime.ResetActiveGoal(MakeUuid(21));

    EXPECT_FALSE(runtime.ObserveFeedback(MakeUuid(22), std::vector<int32_t>({9, 9})));
    auto missing = runtime.ValidateFeedbackPrefix(std::vector<int32_t>({0, 1, 1}));
    EXPECT_FALSE(missing.available);
    EXPECT_TRUE(missing.ok);

    EXPECT_TRUE(runtime.ObserveFeedback(MakeUuid(21), std::vector<int32_t>({0, 1})));
    const auto valid = runtime.ValidateFeedbackPrefix(std::vector<int32_t>({0, 1, 1, 2}));
    EXPECT_TRUE(valid.available);
    EXPECT_TRUE(valid.ok);
    EXPECT_EQ(valid.sequence, std::vector<int32_t>({0, 1}));

    EXPECT_TRUE(runtime.ObserveFeedback(MakeUuid(21), std::vector<int32_t>({0, 2})));
    const auto invalid = runtime.ValidateFeedbackPrefix(std::vector<int32_t>({0, 1, 1, 2}));
    EXPECT_TRUE(invalid.available);
    EXPECT_FALSE(invalid.ok);
    EXPECT_EQ(invalid.sequence, std::vector<int32_t>({0, 2}));
}

TEST(FibonacciActionClientRuntime, SummarizesMatchingStatusCountersAndTerminalMask)
{
    TestClientRuntime runtime;
    runtime.ResetActiveGoal(MakeUuid(31));

    runtime.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(32)}, .status = 2}}));
    auto missing = runtime.SummarizeTerminalStatus(4);
    EXPECT_FALSE(missing.available);
    EXPECT_EQ(missing.observed_arrays, 1U);
    EXPECT_EQ(missing.matched_statuses, 0U);

    runtime.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(31)}, .status = 2},
                                 TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(31)}, .status = 4}}));
    const auto summary = runtime.SummarizeTerminalStatus(4);
    EXPECT_TRUE(summary.available);
    EXPECT_EQ(summary.observed_arrays, 2U);
    EXPECT_EQ(summary.matched_statuses, 2U);
    EXPECT_EQ(summary.latest_status, 4);
    EXPECT_TRUE(summary.saw_terminal);
    EXPECT_NE(summary.observed_status_mask & TestClientRuntime::StatusMaskBit(2), 0U);
    EXPECT_NE(summary.observed_status_mask & TestClientRuntime::StatusMaskBit(4), 0U);
}

TEST(FibonacciActionClientRuntime, ResetClearsFeedbackAndStatusObservationForNewGoal)
{
    TestClientRuntime runtime;
    runtime.ResetActiveGoal(MakeUuid(41));
    ASSERT_TRUE(runtime.ObserveFeedback(MakeUuid(41), std::vector<int32_t>({0, 1})));
    runtime.ObserveStatusList(
        std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(41)}, .status = 4}}));

    runtime.ResetActiveGoal(MakeUuid(42));
    EXPECT_FALSE(runtime.ValidateFeedbackPrefix(std::vector<int32_t>({0, 1})).available);
    auto summary = runtime.SummarizeTerminalStatus(4);
    EXPECT_FALSE(summary.available);
    EXPECT_EQ(summary.observed_arrays, 0U);
    EXPECT_EQ(summary.matched_statuses, 0U);
    EXPECT_FALSE(runtime.ObserveFeedback(MakeUuid(41), std::vector<int32_t>({0, 1})));
    EXPECT_TRUE(runtime.ObserveFeedback(MakeUuid(42), std::vector<int32_t>({0})));
}

TEST(FibonacciActionClientRuntime, SaturatesCountersAndIgnoresOutOfRangeStatusMaskBits)
{
    EXPECT_EQ(TestClientRuntime::SaturatingIncrement(TestClientRuntime::OBSERVATION_CAP - 1, 10),
              TestClientRuntime::OBSERVATION_CAP);
    EXPECT_EQ(TestClientRuntime::SaturatingIncrement(TestClientRuntime::OBSERVATION_CAP, 1),
              TestClientRuntime::OBSERVATION_CAP);
    EXPECT_EQ(TestClientRuntime::StatusMaskBit(-1), 0U);
    EXPECT_EQ(TestClientRuntime::StatusMaskBit(32), 0U);

    TestClientRuntime runtime;
    runtime.ResetActiveGoal(MakeUuid(51));
    for (std::size_t i = 0; i < TestClientRuntime::OBSERVATION_CAP + 5; ++i) {
        runtime.ObserveStatusList(
            std::vector<TestStatus>({TestStatus{.goal_info = TestGoalInfo{.goal_id = MakeUuid(51)}, .status = 32}}));
    }
    const auto summary = runtime.SummarizeTerminalStatus(32);
    EXPECT_TRUE(summary.available);
    EXPECT_EQ(summary.observed_arrays, TestClientRuntime::OBSERVATION_CAP);
    EXPECT_EQ(summary.matched_statuses, TestClientRuntime::OBSERVATION_CAP);
    EXPECT_EQ(summary.latest_status, 32);
    EXPECT_EQ(summary.observed_status_mask, 0U);
    EXPECT_FALSE(summary.saw_terminal);
}

} // namespace
} // namespace ibmw::samples::ros2_action_fibonacci
