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

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <example_interfaces/action/fibonacci.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_action/rclcpp_action.hpp>

namespace {

// Exit code of a command-line usage error.
constexpr int EXIT_CODE_USAGE = 2;
constexpr std::chrono::milliseconds SPIN_POLL_INTERVAL{10};
// Each Fibonacci term is the sum of the previous two; that many seed terms (0, 1).
constexpr int FIBONACCI_RECURRENCE_ORDER = 2;

using Fibonacci = example_interfaces::action::Fibonacci;
using GoalHandleFibonacci = rclcpp_action::ClientGoalHandle<Fibonacci>;

constexpr int32_t kMaxFibonacciOrder = 47;

struct Options {
    std::string action_name = "/fibonacci";
    std::string mode = "success";
    int order = 8;
    int cancel_delay_ms = 250;
    int server_wait_seconds = 10;
    int result_wait_seconds = 20;
    bool show_help = false;
};

std::string JoinSequence(const std::vector<int32_t>& sequence)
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

std::vector<int32_t> BuildExpectedSequence(int order)
{
    std::vector<int32_t> expected;
    expected.reserve(static_cast<std::size_t>(order));
    if (order >= 1) {
        expected.push_back(0);
    }
    if (order >= FIBONACCI_RECURRENCE_ORDER) {
        expected.push_back(1);
    }
    for (int i = FIBONACCI_RECURRENCE_ORDER; i < order; ++i) {
        expected.push_back(expected[static_cast<std::size_t>(i - 1)] +
                           expected[static_cast<std::size_t>(i - FIBONACCI_RECURRENCE_ORDER)]);
    }
    return expected;
}

bool IsExpectedSequence(const std::vector<int32_t>& sequence, int order)
{
    return sequence == BuildExpectedSequence(order);
}

// Parses the whole of `text` as a base-10 int; reports `flag` on failure.
bool ParseIntArg(const char* flag, const char* text, int& out)
{
    const char* end = text + std::strlen(text);
    int value = 0;
    const auto [ptr, ec] = std::from_chars(text, end, value);
    if (*text == '\0' || ec != std::errc() || ptr != end) {
        std::cerr << "[FAIL] Invalid value for " << flag << ": '" << text << "'" << std::endl;
        return false;
    }
    out = value;
    return true;
}

struct IntOption {
    const char* flag;
    int Options::*field;
};

constexpr IntOption INT_OPTIONS[] = {
    {"--order", &Options::order},
    {"--cancel-delay-ms", &Options::cancel_delay_ms},
    {"--server-wait-seconds", &Options::server_wait_seconds},
    {"--result-wait-seconds", &Options::result_wait_seconds},
};

const IntOption* FindIntOption(const std::string& arg)
{
    for (const auto& option : INT_OPTIONS) {
        if (arg == option.flag) {
            return &option;
        }
    }
    return nullptr;
}

bool IsValueOption(const std::string& arg)
{
    return arg == "--action-name" || arg == "--mode" || FindIntOption(arg) != nullptr;
}

// Applies one option that takes a value; false after the failure message.
bool SetValueOption(const std::string& arg, const char* value, Options& options)
{
    if (arg == "--action-name") {
        options.action_name = value;
        return true;
    }
    if (arg == "--mode") {
        options.mode = value;
        return true;
    }
    const IntOption* option = FindIntOption(arg);
    return ParseIntArg(option->flag, value, options.*(option->field));
}

void PrintUsage()
{
    std::cout << "Usage: fibonacci_action_client [options]\n"
                 "  --mode <success|cancel|reject> Validation case (default: success)\n"
                 "  --order <n>                    Goal order (default: 8)\n"
                 "  --action-name <name>           Action name (default: /fibonacci)\n"
                 "  --cancel-delay-ms <ms>         Delay before cancel in cancel mode (default: 250)\n"
                 "  --server-wait-seconds <sec>    Wait for action server (default: 10)\n"
                 "  --result-wait-seconds <sec>    Wait for terminal result (default: 20)\n";
}

bool ValidateOptions(const Options& options)
{
    if (options.mode != "success" && options.mode != "cancel" && options.mode != "reject") {
        std::cerr << "Unsupported mode: " << options.mode << std::endl;
        return false;
    }
    if (options.order <= 0 || options.order > kMaxFibonacciOrder) {
        std::cerr << "--order must be in range 1.." << kMaxFibonacciOrder << std::endl;
        return false;
    }
    if (options.server_wait_seconds <= 0 || options.result_wait_seconds <= 0 || options.cancel_delay_ms < 0) {
        std::cerr << "Invalid timeout values" << std::endl;
        return false;
    }
    return true;
}

std::optional<Options> ParseArgs(int argc, char* argv[])
{
    Options options;
    int i = 1;
    while (i < argc) {
        const std::string arg = argv[i++];
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            options.show_help = true;
            return options;
        }
        if (!IsValueOption(arg)) {
            std::cerr << "Unknown argument: " << arg << std::endl;
            return std::nullopt;
        }
        if (i >= argc) {
            std::cerr << "Missing value for " << arg << std::endl;
            return std::nullopt;
        }
        if (!SetValueOption(arg, argv[i++], options)) {
            return std::nullopt;
        }
    }

    if (!ValidateOptions(options)) {
        return std::nullopt;
    }
    return options;
}

int Fail(const std::string& message)
{
    std::cerr << "[FAIL] " << message << std::endl;
    return 1;
}

struct RosScope {
    RosScope(int argc, char* argv[]) { rclcpp::init(argc, argv); }
    ~RosScope() { rclcpp::shutdown(); }
};

template <typename FutureT>
bool SpinUntilReady(rclcpp::Executor& executor, const FutureT& future,
                    const std::chrono::steady_clock::time_point& deadline)
{
    while (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        executor.spin_some();
        std::this_thread::sleep_for(SPIN_POLL_INTERVAL);
    }
    return true;
}

struct FeedbackRecord {
    bool sawFeedback = false;
    std::vector<int32_t> lastFeedbackSequence;
};

rclcpp_action::Client<Fibonacci>::SendGoalOptions MakeSendGoalOptions(
    std::promise<void>& goalResponsePromise, std::promise<GoalHandleFibonacci::WrappedResult>& resultPromise,
    FeedbackRecord& feedbackRecord)
{
    rclcpp_action::Client<Fibonacci>::SendGoalOptions sendGoalOptions;
    sendGoalOptions.goal_response_callback =
        [&goalResponsePromise](const GoalHandleFibonacci::SharedPtr& goalHandle) mutable {
            std::cout << (goalHandle ? "[INFO] Goal accepted" : "[INFO] Goal rejected") << std::endl;
            goalResponsePromise.set_value();
        };
    sendGoalOptions.feedback_callback = [&feedbackRecord](
                                            GoalHandleFibonacci::SharedPtr,
                                            const std::shared_ptr<const Fibonacci::Feedback>& feedback) mutable {
        feedbackRecord.sawFeedback = true;
        feedbackRecord.lastFeedbackSequence = feedback->sequence;
        std::cout << "[INFO] Feedback sequence=" << JoinSequence(feedbackRecord.lastFeedbackSequence) << std::endl;
    };
    sendGoalOptions.result_callback = [&resultPromise](const GoalHandleFibonacci::WrappedResult& result) mutable {
        resultPromise.set_value(result);
    };
    return sendGoalOptions;
}

// Cancels the accepted goal; false after the failure message.
bool CancelGoal(rclcpp_action::Client<Fibonacci>& client, rclcpp::Executor& executor,
                const GoalHandleFibonacci::SharedPtr& goalHandle, const Options& options)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(options.cancel_delay_ms));
    auto cancelFuture = client.async_cancel_goal(goalHandle);
    const auto cancelDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(options.result_wait_seconds);
    if (!SpinUntilReady(executor, cancelFuture, cancelDeadline)) {
        static_cast<void>(Fail("timed out waiting for cancel response"));
        return false;
    }

    const auto cancelResponse = cancelFuture.get();
    std::cout << "[INFO] Cancel return_code=" << cancelResponse->return_code;
    std::cout << " goals_canceling=" << cancelResponse->goals_canceling.size() << std::endl;
    if (cancelResponse->return_code != 0) {
        static_cast<void>(Fail("cancel request was not accepted"));
        return false;
    }
    return true;
}

bool IsPrefix(const std::vector<int32_t>& prefix, const std::vector<int32_t>& sequence)
{
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (prefix[i] != sequence[i]) {
            return false;
        }
    }
    return true;
}

int CheckSuccessResult(const GoalHandleFibonacci::WrappedResult& wrappedResult, const Options& options,
                       const FeedbackRecord& feedbackRecord)
{
    if (wrappedResult.code != rclcpp_action::ResultCode::SUCCEEDED) {
        return Fail("expected SUCCEEDED result code");
    }
    const auto& resultSequence = wrappedResult.result->sequence;
    std::cout << "[INFO] Result sequence=" << JoinSequence(resultSequence) << std::endl;
    if (!IsExpectedSequence(resultSequence, options.order)) {
        return Fail("result sequence does not equal the expected Fibonacci order");
    }
    if (!feedbackRecord.sawFeedback) {
        return Fail("expected at least one feedback callback before success result");
    }
    const auto& lastFeedbackSequence = feedbackRecord.lastFeedbackSequence;
    if (lastFeedbackSequence.size() > resultSequence.size()) {
        return Fail("feedback sequence was longer than final result sequence");
    }
    if (!IsPrefix(lastFeedbackSequence, resultSequence)) {
        return Fail("feedback sequence was not a prefix of the final result sequence");
    }
    std::cout << "[PASS] Success case matched deterministic Fibonacci result" << std::endl;
    return 0;
}

// Sends the goal and checks the outcome of the selected mode; returns the exit code.
int RunGoal(rclcpp_action::Client<Fibonacci>& client, rclcpp::Executor& executor, const Options& options)
{
    Fibonacci::Goal goal;
    goal.order = options.order;

    std::promise<void> goalResponsePromise;
    std::promise<GoalHandleFibonacci::WrappedResult> resultPromise;
    auto goalResponseFuture = goalResponsePromise.get_future();
    auto resultFuture = resultPromise.get_future();

    FeedbackRecord feedbackRecord;
    const auto sendGoalOptions = MakeSendGoalOptions(goalResponsePromise, resultPromise, feedbackRecord);

    auto sendGoalFuture = client.async_send_goal(goal, sendGoalOptions);
    const auto goalDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(options.result_wait_seconds);
    if (!SpinUntilReady(executor, goalResponseFuture, goalDeadline)) {
        return Fail("timed out waiting for goal response callback");
    }

    auto goalHandle = sendGoalFuture.get();
    if (options.mode == "reject") {
        if (goalHandle) {
            return Fail("expected goal rejection from server");
        }
        std::cout << "[PASS] Reject case observed goal rejection" << std::endl;
        return 0;
    }
    if (!goalHandle) {
        return Fail("goal was rejected by server");
    }

    if (options.mode == "cancel" && !CancelGoal(client, executor, goalHandle, options)) {
        return 1;
    }

    const auto resultDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(options.result_wait_seconds);
    if (!SpinUntilReady(executor, resultFuture, resultDeadline)) {
        return Fail("timed out waiting for terminal result");
    }

    const auto wrappedResult = resultFuture.get();
    if (options.mode == "success") {
        return CheckSuccessResult(wrappedResult, options, feedbackRecord);
    }

    if (wrappedResult.code != rclcpp_action::ResultCode::CANCELED) {
        return Fail("expected CANCELED result code in cancel mode");
    }
    std::cout << "[PASS] Cancel case reached terminal CANCELED status" << std::endl;
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    const auto options = ParseArgs(argc, argv);
    if (!options.has_value()) {
        return EXIT_CODE_USAGE;
    }
    if (options->show_help) {
        return 0;
    }

    RosScope rosScope(argc, argv);

    auto node = rclcpp::Node::make_shared("ibmw_fibonacci_action_ros2_client");
    auto client = rclcpp_action::create_client<Fibonacci>(node, options->action_name);
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node);

    std::cout << "[INFO] action_name=" << options->action_name << " mode=" << options->mode;
    std::cout << " order=" << options->order << std::endl;

    if (!client->wait_for_action_server(std::chrono::seconds(options->server_wait_seconds))) {
        return Fail("action server not available within timeout");
    }

    return RunGoal(*client, executor, *options);
}
