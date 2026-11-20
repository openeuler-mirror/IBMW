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

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <action_msgs/msg/goal_status.hpp>
#include <action_msgs/msg/goal_status_array.hpp>
#include <action_msgs/msg/detail/goal_status_array__rosidl_typesupport_fastrtps_cpp.hpp>
#include <action_msgs/srv/cancel_goal.hpp>
#include <action_msgs/srv/detail/cancel_goal__rosidl_typesupport_fastrtps_cpp.hpp>
#include <example_interfaces/action/detail/fibonacci__rosidl_typesupport_fastrtps_cpp.hpp>
#include <example_interfaces/action/fibonacci.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>
#if __has_include(<fastdds/rtps/common/SampleIdentity.hpp>)
#include <fastdds/rtps/common/SampleIdentity.hpp>
#else
#include <fastdds/rtps/common/SampleIdentity.h>
#endif
#include "cpp/action/client.h"
#include "../../ros2_action_fibonacci_common/fibonacci_action_client_runtime.h"
#include "../../ros2_action_fibonacci_common/fibonacci_action_common.h"
#include "../../ros2_action_fibonacci_common/fibonacci_action_fastdds_helpers.h"
#include "../../ros2_action_fibonacci_common/fibonacci_action_fastdds_typesupport.h"
#include "../../ros2_action_fibonacci_common/fibonacci_action_traits.h"

namespace {

// Exit code of a command-line usage error.
constexpr int EXIT_CODE_USAGE = 2;
constexpr std::chrono::milliseconds ENDPOINT_POLL_INTERVAL{50};

namespace dds = eprosima::fastdds::dds;
namespace rtps = ibmw::internal::ros2_action_dds::rtps_compat;
namespace action_client = ibmw::action::client;
#if IBMW_ACTION_HAS_MODERN_FASTDDS
inline constexpr auto RETURN_OK = eprosima::fastdds::dds::RETCODE_OK;
#else
inline constexpr auto RETURN_OK = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
#endif
using Clock = std::chrono::steady_clock;
using Fibonacci = example_interfaces::action::Fibonacci;
using Traits = ibmw::action::ActionTraits<Fibonacci>;
namespace action_common = ibmw::samples::ros2_action_fibonacci;
using action_common::MakeTypeSupport;

template <typename RspT>
using ServiceCallResult = action_client::ServiceCallResult<RspT>;

template <typename ReqT, typename RspT>
using ServiceClientEndpoint = action_client::ServiceClientEndpoint<ReqT, RspT>;

struct Options {
    std::string mode = "success";
    int32_t order = 8;
    std::string actionName = "/fibonacci";
    uint32_t domainId = 0;
    int serverWaitSeconds = 10;
    int resultWaitSeconds = 10;
    bool showHelp = false;
};

struct FeedbackState {
    std::mutex mutex;
    action_common::FibonacciActionClientRuntime runtime;
};

struct StatusState {
    std::mutex mutex;
    action_common::FibonacciActionClientRuntime runtime;
};

class FeedbackListener final : public dds::DataReaderListener {
public:
    explicit FeedbackListener(FeedbackState& state) : state_(state) {}

    void on_data_available(dds::DataReader* reader) override
    {
        dds::SampleInfo sampleInfo;
        Traits::FeedbackMessage message;
        while (reader->take_next_sample(&message, &sampleInfo) == RETURN_OK) {
            if (!sampleInfo.valid_data) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.runtime.ObserveFeedback(message.goal_id, message.feedback.sequence);
            }
            message = Traits::FeedbackMessage();
        }
    }

private:
    FeedbackState& state_;
};

class StatusListener final : public dds::DataReaderListener {
public:
    explicit StatusListener(StatusState& state) : state_(state) {}

    void on_data_available(dds::DataReader* reader) override
    {
        dds::SampleInfo sampleInfo;
        action_msgs::msg::GoalStatusArray array;
        while (reader->take_next_sample(&array, &sampleInfo) == RETURN_OK) {
            if (!sampleInfo.valid_data) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.runtime.ObserveStatusList(array.status_list);
            }
            array = action_msgs::msg::GoalStatusArray();
        }
    }

private:
    StatusState& state_;
};

std::optional<uint32_t> ReadDefaultDomainId()
{
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    if (domain == nullptr || std::strlen(domain) == 0U) {
        return 0U;
    }
    uint32_t domainId = 0;
    if (!action_common::ParseInteger<uint32_t>(domain, 0, action_common::MAX_DOMAIN_ID, domainId)) {
        std::cerr << "[FAIL] Invalid value for ROS_DOMAIN_ID: '" << domain << "'" << std::endl;
        return std::nullopt;
    }
    return domainId;
}

void PrintUsage()
{
    std::cout << "Usage: fibonacci_action_dds_client [options]\n"
                 "  --mode <success|cancel>          Validation mode (default: success)\n"
                 "  --order <n>                      Fibonacci goal order (default: 8)\n"
                 "  --action-name <name>             Action name (default: /fibonacci)\n"
                 "  --domain-id <id>                 DDS domain id (default: ROS_DOMAIN_ID or 0)\n"
                 "  --server-wait-seconds <seconds>  Endpoint match wait (default: 10)\n"
                 "  --result-wait-seconds <seconds>  Result wait timeout (default: 10)\n"
                 "  --help                           Show this message\n";
}

bool ParseIntOption(const char* flag, const char* value, int& out)
{
    if (!action_common::ParseInteger(value, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), out)) {
        std::cerr << "[FAIL] Invalid value for " << flag << ": '" << value << "'" << std::endl;
        return false;
    }
    return true;
}

bool IsValueOption(const std::string& arg)
{
    return arg == "--mode" || arg == "--order" || arg == "--action-name" || arg == "--domain-id" ||
           arg == "--server-wait-seconds" || arg == "--result-wait-seconds";
}

// Applies one option that takes a value; false after the failure message.
bool SetValueOption(const std::string& arg, const char* value, Options& options, bool& domainIdSet)
{
    if (arg == "--mode") {
        options.mode = value;
        return true;
    }
    if (arg == "--order") {
        return ParseIntOption("--order", value, options.order);
    }
    if (arg == "--action-name") {
        options.actionName = value;
        return true;
    }
    if (arg == "--domain-id") {
        if (!action_common::ParseInteger<uint32_t>(value, 0, action_common::MAX_DOMAIN_ID, options.domainId)) {
            std::cerr << "[FAIL] Invalid value for --domain-id: '" << value << "'" << std::endl;
            return false;
        }
        domainIdSet = true;
        return true;
    }
    if (arg == "--server-wait-seconds") {
        return ParseIntOption("--server-wait-seconds", value, options.serverWaitSeconds);
    }
    return ParseIntOption("--result-wait-seconds", value, options.resultWaitSeconds);
}

// Fills in the default domain id and checks the option values.
bool FinishOptions(Options& options, bool domainIdSet)
{
    if (!domainIdSet) {
        const auto domainId = ReadDefaultDomainId();
        if (!domainId.has_value()) {
            return false;
        }
        options.domainId = *domainId;
    }
    if (options.mode != "success" && options.mode != "cancel") {
        std::cerr << "[FAIL] --mode must be success or cancel" << std::endl;
        return false;
    }
    if (!action_common::IsValidGoalOrder(options.order)) {
        std::cerr << "[FAIL] --order must be in range 1.." << action_common::MAX_FIBONACCI_ORDER << std::endl;
        return false;
    }
    if (options.serverWaitSeconds < 0 || options.resultWaitSeconds < 0) {
        std::cerr << "[FAIL] wait timeouts must be >= 0" << std::endl;
        return false;
    }
    return true;
}

std::optional<Options> ParseArgs(int argc, char* argv[])
{
    Options options;
    bool domainIdSet = false;
    int i = 1;
    while (i < argc) {
        const std::string arg = argv[i++];
        if (arg == "--help" || arg == "-h") {
            options.showHelp = true;
            PrintUsage();
            return options;
        }
        if (!IsValueOption(arg)) {
            std::cerr << "[FAIL] Unknown argument: " << arg << std::endl;
            return std::nullopt;
        }
        if (i >= argc) {
            std::cerr << "[FAIL] Missing value for " << arg << std::endl;
            return std::nullopt;
        }
        if (!SetValueOption(arg, argv[i++], options, domainIdSet)) {
            return std::nullopt;
        }
    }

    if (!FinishOptions(options, domainIdSet)) {
        return std::nullopt;
    }
    return options;
}

unique_identifier_msgs::msg::UUID MakeGoalId()
{
    unique_identifier_msgs::msg::UUID uuid;
    const auto now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
    for (std::size_t i = 0; i < uuid.uuid.size(); ++i) {
        uuid.uuid[i] = static_cast<uint8_t>((now >> ((i % 8U) * 8U)) ^ (0xA5U + i));
    }
    return uuid;
}

bool SequenceMatches(const std::vector<int32_t>& actual, const std::vector<int32_t>& expected)
{
    return actual == expected;
}

class FibonacciActionClient {
public:
    explicit FibonacciActionClient(Options options) : options_(std::move(options)) {}
    ~FibonacciActionClient() { Stop(); }

    bool Start()
    {
        dds::DomainParticipantQos pqos;
        pqos.name("ibmw_fibonacci_action_dds_client");
        participant_ = dds::DomainParticipantFactory::get_instance()->create_participant(options_.domainId, pqos);
        if (participant_ == nullptr) {
            std::cerr << "[FAIL] create_participant failed" << std::endl;
            return false;
        }
        publisher_ = participant_->create_publisher(dds::PUBLISHER_QOS_DEFAULT);
        subscriber_ = participant_->create_subscriber(dds::SUBSCRIBER_QOS_DEFAULT);
        if (publisher_ == nullptr || subscriber_ == nullptr) {
            std::cerr << "[FAIL] create publisher/subscriber failed" << std::endl;
            return false;
        }

        const auto endpointNames = action_common::MakeEndpointNames(options_.actionName);
        if (!sendGoal_.Create(participant_, publisher_, subscriber_, endpointNames.send_goal_request,
                              endpointNames.send_goal_reply)) {
            return false;
        }
        if (!getResult_.Create(participant_, publisher_, subscriber_, endpointNames.get_result_request,
                               endpointNames.get_result_reply)) {
            return false;
        }
        if (!cancelGoal_.Create(participant_, publisher_, subscriber_, endpointNames.cancel_goal_request,
                                endpointNames.cancel_goal_reply)) {
            return false;
        }
        if (!CreateFeedbackReader(endpointNames.feedback)) {
            return false;
        }
        return CreateStatusReader(endpointNames.status);
    }

    int RunSuccess()
    {
        if (!WaitForServer()) {
            return 1;
        }

        const auto goalId = MakeGoalId();
        ResetObservationForGoal(goalId);
        if (!SendGoal(goalId)) {
            return 1;
        }

        const auto resultResponse = GetResult(goalId, action_msgs::msg::GoalStatus::STATUS_SUCCEEDED, "succeeded");
        if (!resultResponse.has_value()) {
            return 1;
        }

        const std::vector<int32_t> expected = action_common::BuildFibonacciSequence(options_.order);
        if (!SequenceMatches(resultResponse->result.sequence, expected)) {
            std::cerr << "[FAIL] expected result " << action_common::JoinSequence(expected) << ", got ";
            std::cerr << action_common::JoinSequence(resultResponse->result.sequence) << std::endl;
            return 1;
        }

        std::cout << "[INFO] Goal accepted" << std::endl;
        std::cout << "[INFO] Result sequence=" << action_common::JoinSequence(resultResponse->result.sequence);
        std::cout << std::endl;
        if (!ValidateFeedbackIfAvailable(expected)) {
            return 1;
        }
        ObserveStatusIfAvailable(resultResponse->status);
        std::cout << "[PASS] Success case matched deterministic Fibonacci result" << std::endl;
        return 0;
    }

    int RunCancel()
    {
        if (!WaitForServer()) {
            return 1;
        }

        const auto goalId = MakeGoalId();
        ResetObservationForGoal(goalId);
        if (!SendGoal(goalId)) {
            return 1;
        }

        const auto cancelResponse = CancelGoal(goalId);
        if (!cancelResponse.has_value()) {
            return 1;
        }

        const auto resultResponse = GetResult(goalId, action_msgs::msg::GoalStatus::STATUS_CANCELED, "canceled");
        if (!resultResponse.has_value()) {
            return 1;
        }

        std::cout << "[INFO] Goal accepted" << std::endl;
        std::cout << "[INFO] Cancel response return_code=" << static_cast<int>(cancelResponse->return_code);
        std::cout << " goals_canceling=" << cancelResponse->goals_canceling.size() << std::endl;
        std::cout << "[INFO] Cancel matched submitted goal id" << std::endl;
        std::cout << "[INFO] Result status=" << static_cast<int>(resultResponse->status) << std::endl;
        std::cout << "[INFO] Result sequence=" << action_common::JoinSequence(resultResponse->result.sequence);
        std::cout << std::endl;
        if (!ValidateFeedbackIfAvailable(resultResponse->result.sequence)) {
            return 1;
        }
        ObserveStatusIfAvailable(resultResponse->status);
        std::cout << "[PASS] Cancel case matched deterministic Fibonacci cancellation" << std::endl;
        return 0;
    }

private:
    // Sends the goal; false (after the failure message) unless it is accepted.
    bool SendGoal(const unique_identifier_msgs::msg::UUID& goalId)
    {
        const uint32_t sendGoalSequence = 1;
        Traits::SendGoalRequest sendGoalRequest;
        sendGoalRequest.goal_id = goalId;
        sendGoalRequest.goal.order = options_.order;
        const auto sendGoalCall =
            CallService(sendGoal_, sendGoalRequest, sendGoalSequence, std::chrono::seconds(options_.serverWaitSeconds),
                        "send_goal write failed");
        if (!sendGoalCall.write_ok) {
            return false;
        }
        const auto& sendGoalResponse = sendGoalCall.response;
        if (!sendGoalResponse.has_value()) {
            std::cerr << "[FAIL] timed out waiting for send_goal response" << std::endl;
            return false;
        }
        if (!sendGoalResponse->accepted) {
            std::cerr << "[FAIL] send_goal response was rejected" << std::endl;
            return false;
        }
        return true;
    }

    // Cancels the goal; empty (after the failure message) unless the response
    // accepts the cancel of this goal.
    std::optional<action_msgs::srv::CancelGoal::Response> CancelGoal(const unique_identifier_msgs::msg::UUID& goalId)
    {
        const uint32_t cancelSequence = 1;
        action_msgs::srv::CancelGoal::Request cancelRequest;
        cancelRequest.goal_info.goal_id = goalId;
        cancelRequest.goal_info.stamp.sec = 0;
        cancelRequest.goal_info.stamp.nanosec = 0;
        auto cancelCall = CallService(cancelGoal_, cancelRequest, cancelSequence,
                                      std::chrono::seconds(options_.serverWaitSeconds), "cancel_goal write failed");
        if (!cancelCall.write_ok) {
            return std::nullopt;
        }
        auto& cancelResponse = cancelCall.response;
        if (!cancelResponse.has_value()) {
            std::cerr << "[FAIL] timed out waiting for cancel_goal response" << std::endl;
            return std::nullopt;
        }
        if (cancelResponse->return_code != action_msgs::srv::CancelGoal::Response::ERROR_NONE) {
            std::cerr << "[FAIL] expected cancel ERROR_NONE, got " << static_cast<int>(cancelResponse->return_code);
            std::cerr << std::endl;
            return std::nullopt;
        }
        const auto matchingGoal = std::find_if(
            cancelResponse->goals_canceling.begin(), cancelResponse->goals_canceling.end(),
            [&goalId](const action_msgs::msg::GoalInfo& info) { return info.goal_id.uuid == goalId.uuid; });
        if (matchingGoal == cancelResponse->goals_canceling.end()) {
            std::cerr << "[FAIL] cancel response did not include the submitted goal id" << std::endl;
            return std::nullopt;
        }
        return std::move(cancelResponse);
    }

    // Gets the goal result; empty (after the failure message) unless it has
    // the expected status.
    std::optional<Traits::GetResultResponse> GetResult(const unique_identifier_msgs::msg::UUID& goalId,
                                                       int8_t expectedStatus, const char* statusName)
    {
        const uint32_t getResultSequence = 1;
        Traits::GetResultRequest resultRequest;
        resultRequest.goal_id = goalId;
        auto resultCall = CallService(getResult_, resultRequest, getResultSequence,
                                      std::chrono::seconds(options_.resultWaitSeconds), "get_result write failed");
        if (!resultCall.write_ok) {
            return std::nullopt;
        }
        auto& resultResponse = resultCall.response;
        if (!resultResponse.has_value()) {
            std::cerr << "[FAIL] timed out waiting for get_result response" << std::endl;
            return std::nullopt;
        }
        if (resultResponse->status != expectedStatus) {
            std::cerr << "[FAIL] expected " << statusName << " status, got ";
            std::cerr << static_cast<int>(resultResponse->status);
            std::cerr << std::endl;
            return std::nullopt;
        }
        return std::move(resultResponse);
    }

    template <typename ReqT, typename RspT>
    ServiceCallResult<RspT> CallService(ServiceClientEndpoint<ReqT, RspT>& endpoint, ReqT& request, uint32_t sequence,
                                        std::chrono::seconds timeout, const char* writeFailureMessage)
    {
        return action_client::CallService(endpoint, request, sequence, timeout, writeFailureMessage);
    }

    bool WaitForServer() const
    {
        const auto timeout = std::chrono::seconds(options_.serverWaitSeconds);
        if (!sendGoal_.WaitForServer(timeout)) {
            std::cerr << "[FAIL] timed out waiting for send_goal endpoints" << std::endl;
            return false;
        }
        if (!getResult_.WaitForServer(timeout)) {
            std::cerr << "[FAIL] timed out waiting for get_result endpoints" << std::endl;
            return false;
        }
        if (!cancelGoal_.WaitForServer(timeout)) {
            std::cerr << "[FAIL] timed out waiting for cancel_goal endpoints" << std::endl;
            return false;
        }
        if (!WaitForStatusEndpoint(timeout)) {
            std::cerr << "[WARN] timed out waiting for status endpoint; continuing without status observations";
            std::cerr << std::endl;
        }
        return true;
    }

    bool CreateFeedbackReader(const std::string& topicName)
    {
        feedbackTs_ = MakeTypeSupport<Traits::FeedbackMessage>();
        feedbackTs_.register_type(participant_);
        feedbackTopic_ = participant_->create_topic(topicName, feedbackTs_.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        if (feedbackTopic_ == nullptr) {
            std::cerr << "[FAIL] create feedback topic failed: " << topicName << std::endl;
            return false;
        }
        dds::DataReaderQos qos;
        action_common::ApplyFeedbackEndpointQos(qos);
        feedbackReader_ = subscriber_->create_datareader(feedbackTopic_, qos);
        if (feedbackReader_ == nullptr) {
            std::cerr << "[FAIL] create feedback reader failed: " << topicName << std::endl;
            return false;
        }
        return true;
    }

    bool CreateStatusReader(const std::string& topicName)
    {
        statusTs_ = MakeTypeSupport<action_msgs::msg::GoalStatusArray>();
        statusTs_.register_type(participant_);
        statusTopic_ = participant_->create_topic(topicName, statusTs_.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        if (statusTopic_ == nullptr) {
            std::cerr << "[FAIL] create status topic failed: " << topicName << std::endl;
            return false;
        }
        dds::DataReaderQos qos;
        action_common::ApplyStatusEndpointQos(qos);
        statusReader_ = subscriber_->create_datareader(statusTopic_, qos);
        if (statusReader_ == nullptr) {
            std::cerr << "[FAIL] create status reader failed: " << topicName << std::endl;
            return false;
        }
        return true;
    }

    bool WaitForStatusEndpoint(std::chrono::seconds timeout) const
    {
        const auto deadline = Clock::now() + timeout;
        while (Clock::now() <= deadline) {
            dds::SubscriptionMatchedStatus subscriptionStatus;
            const bool subscriptionOk = statusReader_->get_subscription_matched_status(subscriptionStatus) == RETURN_OK;
            if (subscriptionOk && subscriptionStatus.current_count > 0) {
                return true;
            }
            std::this_thread::sleep_for(ENDPOINT_POLL_INTERVAL);
        }
        return false;
    }

    bool ValidateFeedbackIfAvailable(const std::vector<int32_t>& expected) const
    {
        std::lock_guard<std::mutex> lock(feedbackState_.mutex);
        const auto validation = feedbackState_.runtime.ValidateFeedbackPrefix(expected);
        if (!validation.available) {
            return true;
        }
        if (!validation.ok) {
            std::cerr << "[FAIL] feedback for goal did not match expected Fibonacci prefix: ";
            std::cerr << action_common::JoinSequence(validation.sequence) << std::endl;
            return false;
        }
        std::cout << "[INFO] Feedback sequence=" << action_common::JoinSequence(validation.sequence) << std::endl;
        return true;
    }

    void DetachObservationListeners()
    {
        if (feedbackReader_ != nullptr) {
            feedbackReader_->set_listener(nullptr);
        }
        feedbackListener_.reset();
        if (statusReader_ != nullptr) {
            statusReader_->set_listener(nullptr);
        }
        statusListener_.reset();
    }

    void ResetObservationForGoal(const unique_identifier_msgs::msg::UUID& goalId)
    {
        DetachObservationListeners();
        {
            std::lock_guard<std::mutex> lock(feedbackState_.mutex);
            feedbackState_.runtime.ResetActiveGoal(goalId);
        }
        {
            std::lock_guard<std::mutex> lock(statusState_.mutex);
            statusState_.runtime.ResetActiveGoal(goalId);
        }
        feedbackListener_ = std::make_unique<FeedbackListener>(feedbackState_);
        feedbackReader_->set_listener(feedbackListener_.get());
        statusListener_ = std::make_unique<StatusListener>(statusState_);
        statusReader_->set_listener(statusListener_.get());
    }

    void ObserveStatusIfAvailable(int8_t terminalStatus) const
    {
        std::lock_guard<std::mutex> lock(statusState_.mutex);
        const auto summary = statusState_.runtime.SummarizeTerminalStatus(terminalStatus);
        if (!summary.available) {
            return;
        }
        std::cout << "[INFO] Status arrays observed=" << summary.observed_arrays;
        std::cout << " matched_statuses=" << summary.matched_statuses;
        std::cout << " saw_terminal=" << (summary.saw_terminal ? "true" : "false");
        std::cout << " latest_status=" << static_cast<int>(summary.latest_status) << std::endl;
    }

    void Stop()
    {
        if (participant_ != nullptr) {
            sendGoal_.DetachListener();
            getResult_.DetachListener();
            cancelGoal_.DetachListener();
            DetachObservationListeners();
            dds::DomainParticipantFactory::get_instance()->delete_participant(participant_);
            participant_ = nullptr;
            publisher_ = nullptr;
            subscriber_ = nullptr;
            feedbackReader_ = nullptr;
            statusReader_ = nullptr;
        }
    }

    Options options_;
    dds::DomainParticipant* participant_ = nullptr;
    dds::Publisher* publisher_ = nullptr;
    dds::Subscriber* subscriber_ = nullptr;
    ServiceClientEndpoint<Traits::SendGoalRequest, Traits::SendGoalResponse> sendGoal_;
    ServiceClientEndpoint<Traits::GetResultRequest, Traits::GetResultResponse> getResult_;
    ServiceClientEndpoint<action_msgs::srv::CancelGoal::Request, action_msgs::srv::CancelGoal::Response> cancelGoal_;
    dds::TypeSupport feedbackTs_;
    dds::TypeSupport statusTs_;
    dds::Topic* feedbackTopic_ = nullptr;
    dds::Topic* statusTopic_ = nullptr;
    dds::DataReader* feedbackReader_ = nullptr;
    dds::DataReader* statusReader_ = nullptr;
    mutable FeedbackState feedbackState_;
    mutable StatusState statusState_;
    std::unique_ptr<FeedbackListener> feedbackListener_;
    std::unique_ptr<StatusListener> statusListener_;
};

} // namespace

int main(int argc, char* argv[])
{
    const auto options = ParseArgs(argc, argv);
    if (!options.has_value()) {
        return EXIT_CODE_USAGE;
    }
    if (options->showHelp) {
        return 0;
    }
    FibonacciActionClient client(*options);
    if (!client.Start()) {
        return 1;
    }
    if (options->mode == "cancel") {
        return client.RunCancel();
    }
    return client.RunSuccess();
}
