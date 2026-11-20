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
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

#include <control_msgs/action/gripper_command.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_action/rclcpp_action.hpp>

namespace {

// Exit code of a command-line usage error.
constexpr int EXIT_CODE_USAGE = 2;
constexpr std::chrono::milliseconds SPIN_POLL_INTERVAL{10};

using GripperCommand = control_msgs::action::GripperCommand;
using GoalHandleGripperCommand = rclcpp_action::ClientGoalHandle<GripperCommand>;

struct Options {
    std::string action_name = "/gripper_command";
    std::string mode = "success";
    double position = 0.42;
    double effort = 3.0;
    int cancel_delay_ms = 0;
    int server_wait_seconds = 10;
    int result_wait_seconds = 20;
    bool show_help = false;
};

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

// Parses the whole of `text` as a finite double; reports `flag` on failure.
bool ParseDoubleArg(const char* flag, const char* text, double& out)
{
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(value)) {
        std::cerr << "[FAIL] Invalid value for " << flag << ": '" << text << "'" << std::endl;
        return false;
    }
    out = value;
    return true;
}

template <typename T>
struct NumberOption {
    const char* flag;
    T Options::*field;
};

constexpr NumberOption<double> DOUBLE_OPTIONS[] = {
    {"--position", &Options::position},
    {"--effort", &Options::effort},
};

constexpr NumberOption<int> INT_OPTIONS[] = {
    {"--cancel-delay-ms", &Options::cancel_delay_ms},
    {"--server-wait-seconds", &Options::server_wait_seconds},
    {"--result-wait-seconds", &Options::result_wait_seconds},
};

template <typename T, std::size_t N>
const NumberOption<T>* FindOption(const NumberOption<T> (&options)[N], const std::string& arg)
{
    for (const auto& option : options) {
        if (arg == option.flag) {
            return &option;
        }
    }
    return nullptr;
}

bool IsValueOption(const std::string& arg)
{
    return arg == "--action-name" || arg == "--mode" || FindOption(DOUBLE_OPTIONS, arg) != nullptr ||
           FindOption(INT_OPTIONS, arg) != nullptr;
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
    if (const auto* option = FindOption(DOUBLE_OPTIONS, arg); option != nullptr) {
        return ParseDoubleArg(option->flag, value, options.*(option->field));
    }
    const auto* option = FindOption(INT_OPTIONS, arg);
    return ParseIntArg(option->flag, value, options.*(option->field));
}

void PrintUsage()
{
    std::cout << "Usage: gripper_command_action_client [options]\n"
                 "  --mode <success|cancel>        Validation case (default: success)\n"
                 "  --position <meters>            Target position in [0, 1] (default: 0.42)\n"
                 "  --effort <newtons>             Max effort >= 0 (default: 3.0)\n"
                 "  --action-name <name>           Action name (default: /gripper_command)\n"
                 "  --cancel-delay-ms <ms>         Delay before cancel in cancel mode (default: 0)\n"
                 "  --server-wait-seconds <sec>    Wait for action server (default: 10)\n"
                 "  --result-wait-seconds <sec>    Wait for terminal result (default: 20)\n";
}

bool ValidateOptions(const Options& options)
{
    if (options.mode != "success" && options.mode != "cancel") {
        std::cerr << "Unsupported mode: " << options.mode << std::endl;
        return false;
    }
    if (!std::isfinite(options.position) || !std::isfinite(options.effort) || options.position < 0.0 ||
        options.position > 1.0 || options.effort < 0.0) {
        std::cerr << "Invalid gripper command values" << std::endl;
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

bool CloseEnough(double left, double right)
{
    return std::abs(left - right) <= 1e-6;
}

struct FeedbackRecord {
    bool sawFeedback = false;
    GripperCommand::Feedback lastFeedback;
};

rclcpp_action::Client<GripperCommand>::SendGoalOptions MakeSendGoalOptions(
    std::promise<void>& goalResponsePromise, std::promise<GoalHandleGripperCommand::WrappedResult>& resultPromise,
    FeedbackRecord& feedbackRecord)
{
    rclcpp_action::Client<GripperCommand>::SendGoalOptions sendGoalOptions;
    sendGoalOptions.goal_response_callback =
        [&goalResponsePromise](const GoalHandleGripperCommand::SharedPtr& goalHandle) mutable {
            std::cout << (goalHandle ? "[INFO] Goal accepted" : "[INFO] Goal rejected") << std::endl;
            goalResponsePromise.set_value();
        };
    sendGoalOptions.feedback_callback = [&feedbackRecord](
                                            GoalHandleGripperCommand::SharedPtr,
                                            const std::shared_ptr<const GripperCommand::Feedback>& feedback) mutable {
        feedbackRecord.sawFeedback = true;
        feedbackRecord.lastFeedback = *feedback;
        const auto& lastFeedback = feedbackRecord.lastFeedback;
        std::cout << "[INFO] Feedback position=" << lastFeedback.position << " effort=" << lastFeedback.effort;
        std::cout << " reached_goal=" << lastFeedback.reached_goal << std::endl;
    };
    sendGoalOptions.result_callback = [&resultPromise](const GoalHandleGripperCommand::WrappedResult& result) mutable {
        resultPromise.set_value(result);
    };
    return sendGoalOptions;
}

// Cancels the accepted goal; false after the failure message.
bool CancelGoal(rclcpp_action::Client<GripperCommand>& client, rclcpp::Executor& executor,
                const GoalHandleGripperCommand::SharedPtr& goalHandle, const Options& options)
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

int CheckSuccessResult(const GoalHandleGripperCommand::WrappedResult& wrappedResult, const Options& options,
                       const FeedbackRecord& feedbackRecord)
{
    if (wrappedResult.code != rclcpp_action::ResultCode::SUCCEEDED) {
        return Fail("expected SUCCEEDED result code");
    }
    const auto& result = wrappedResult.result;
    std::cout << "[INFO] Result position=" << result->position << " effort=" << result->effort;
    std::cout << " reached_goal=" << result->reached_goal << std::endl;
    if (!CloseEnough(result->position, options.position) || !CloseEnough(result->effort, options.effort) ||
        result->stalled || !result->reached_goal) {
        return Fail("result fields did not match the expected gripper command outcome");
    }
    if (!feedbackRecord.sawFeedback) {
        return Fail("expected at least one feedback callback before success result");
    }
    if (feedbackRecord.lastFeedback.position < 0.0 || feedbackRecord.lastFeedback.position > options.position) {
        return Fail("feedback position was outside expected range");
    }
    std::cout << "[PASS] Success case matched deterministic GripperCommand result" << std::endl;
    return 0;
}

// Sends the goal and checks the outcome of the selected mode; returns the exit code.
int RunGoal(rclcpp_action::Client<GripperCommand>& client, rclcpp::Executor& executor, const Options& options)
{
    GripperCommand::Goal goal;
    goal.command.position = options.position;
    goal.command.max_effort = options.effort;

    std::promise<void> goalResponsePromise;
    std::promise<GoalHandleGripperCommand::WrappedResult> resultPromise;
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

    auto node = rclcpp::Node::make_shared("ibmw_gripper_command_action_ros2_client");
    auto client = rclcpp_action::create_client<GripperCommand>(node, options->action_name);
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node);

    std::cout << "[INFO] action_name=" << options->action_name << " mode=" << options->mode;
    std::cout << " position=" << options->position << " effort=" << options->effort << std::endl;

    if (!client->wait_for_action_server(std::chrono::seconds(options->server_wait_seconds))) {
        return Fail("action server not available within timeout");
    }

    return RunGoal(*client, executor, *options);
}
