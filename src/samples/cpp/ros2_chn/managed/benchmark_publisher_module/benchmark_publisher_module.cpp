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

#include "benchmark_publisher_module/benchmark_publisher_module.h"
#include "type_support/ros2/ros2_transport.h"

#include "yaml-cpp/yaml.h"

#include "example_ros2/msg/benchmark_message.hpp"
#include "example_ros2/msg/benchmark_signal.hpp"
#include "example_ros2/msg/benchmark_status.hpp"

namespace ibmw::examples::cpp::ros2_chn::benchmark_publisher_module {

namespace {
// WARM_UP signals sent before the first plan, one per WARM_UP_INTERVAL.
constexpr size_t WARM_UP_SIGNAL_COUNT = 10;
constexpr std::chrono::milliseconds WARM_UP_INTERVAL{100};
} // namespace

std::vector<uint8_t> GenerateRandomString(int minLength, int maxLength)
{
    static constexpr std::string_view kChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    srand(time(nullptr));

    int length = rand() % (maxLength - minLength + 1) + minLength;
    std::vector<uint8_t> result;
    result.reserve(length);

    for (int i = 0; i < length; ++i) {
        // Convert characters directly to uint8_t (ASCII value)
        result.push_back(static_cast<uint8_t>(kChars[rand() % kChars.length()]));
    }

    return result;
}

std::vector<uint8_t> GenerateRandomString(int length)
{
    return GenerateRandomString(length, length);
}

std::vector<uint32_t> GenerateLastSendCounts(uint32_t total, uint32_t concurrency)
{
    if (concurrency <= 0) [[unlikely]] {
        return {};
    }
    if (concurrency == 1) {
        return {0, total};
    }

    std::vector<uint32_t> lastSendCounts(concurrency + 1, 0);
    uint32_t baseCount = total / concurrency;

    for (uint32_t i = 1; i < concurrency; ++i) {
        lastSendCounts[i] = lastSendCounts[i - 1] + baseCount;
    }

    lastSendCounts[concurrency] = total;

    return lastSendCounts;
}

bool BenchmarkPublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    try {
        // Read cfg
        auto filePath = core_.GetConfigurator().GetConfigFilePath();
        if (!filePath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
            max_topic_number_ = cfgNode["max_topic_number"].as<uint32_t>();
            max_parallel_number_ = cfgNode["max_parallel_number"].as<uint32_t>();

            if (cfgNode["bench_plans"] && cfgNode["bench_plans"].IsSequence()) {
                for (const auto& benchPlanNode : cfgNode["bench_plans"]) {
                    BenchPlan benchPlan;

                    auto perfMode = benchPlanNode["perf_mode"].as<std::string>();
                    if (perfMode == "multi-topic") {
                        benchPlan.mode = BenchPlan::PerfMod::kMultiTopic;
                    } else if (perfMode == "parallel") {
                        benchPlan.mode = BenchPlan::PerfMod::kParallel;
                    } else {
                        throw ibmw::common::util::IbmwException("Unsupport perf mode: " + perfMode);
                    }

                    if (benchPlan.mode == BenchPlan::PerfMod::kParallel) {
                        benchPlan.parallel_number = benchPlanNode["parallel_number"].as<uint32_t>();
                        MW_REQUIRE(benchPlan.parallel_number <= max_parallel_number_,
                                   "Bench plan parallel number({}) is greater than max parallel number({})",
                                   benchPlan.parallel_number, max_parallel_number_);
                    }

                    if (benchPlan.mode == BenchPlan::PerfMod::kMultiTopic) {
                        benchPlan.topic_number = benchPlanNode["topic_number"].as<uint32_t>();
                        MW_REQUIRE(benchPlan.topic_number <= max_topic_number_,
                                   "Bench plan topic number({}) is greater than max topic number({})",
                                   benchPlan.topic_number, max_topic_number_);
                    }

                    benchPlan.transport_frq = benchPlanNode["transport_frq"].as<uint32_t>();
                    benchPlan.msg_size = benchPlanNode["msg_size"].as<uint32_t>();
                    benchPlan.msg_count = benchPlanNode["msg_count"].as<uint32_t>();

                    bench_plans_.emplace_back(benchPlan);
                }
            }
        }

        // controller
        publish_control_executor_ = core_.GetExecutor().GetExecutor("publish_control_executor");
        MW_REQUIRE(publish_control_executor_, "Get executor 'publish_control_executor' failed.");

        signal_publisher_ = core_.GetTransport().GetPublisher("benchmark_signal");
        MW_REQUIRE(signal_publisher_, "Get publisher for topic 'benchmark_signal' failed.");

        bool ret = ibmw::transport::RegisterSendType<example_ros2::msg::BenchmarkSignal>(signal_publisher_);
        MW_REQUIRE(ret, "Register publish type failed.");

        for (uint32_t ii = 0; ii < std::max(max_parallel_number_, max_topic_number_); ++ii) {
            auto executorName = "publish_executor_" + std::to_string(ii);
            auto executor = core_.GetExecutor().GetExecutor(executorName);
            MW_REQUIRE(executor, "Get executor '{}' failed.", executorName);

            executor_vec_.emplace_back(executor);
        }

        for (uint32_t ii = 0; ii < max_topic_number_; ++ii) {
            auto topicName = "test_topic_" + std::to_string(ii);
            auto publisher = core_.GetTransport().GetPublisher(topicName);
            MW_REQUIRE(publisher, "Get publisher for topic '{}' failed.", topicName);

            bool ret = ibmw::transport::RegisterSendType<example_ros2::msg::BenchmarkMessage>(publisher);
            MW_REQUIRE(ret, "Register publish type failed.");

            publisher_vec_.emplace_back(publisher);
        }
    } catch (const std::exception& e) {
        MW_ERROR("Init failed, {}", e.what());
        return false;
    }

    MW_INFO("Setup succeeded.");

    return true;
}

bool BenchmarkPublisherModule::Run()
{
    try {
        run_flag_ = true;
        publish_control_executor_.Dispatch(std::bind(&BenchmarkPublisherModule::MainLoop, this));
    } catch (const std::exception& e) {
        MW_ERROR("Start failed, {}", e.what());
        return false;
    }

    MW_INFO("Run succeeded.");
    return true;
}

void BenchmarkPublisherModule::Stop()
{
    try {
        if (run_flag_) {
            run_flag_ = false;
            stop_sig_.get_future().wait();
        }
    } catch (const std::exception& e) {
        MW_ERROR("Shutdown failed, {}", e.what());
        return;
    }

    MW_INFO("Stop succeeded.");
}

// Main loop
void BenchmarkPublisherModule::MainLoop()
{
    try {
        MW_INFO("Start Bench.");

        // warm up
        for (size_t ii = 0; ii < WARM_UP_SIGNAL_COUNT; ++ii) {
            example_ros2::msg::BenchmarkSignal beginSignal;
            beginSignal.set__status(example_ros2::msg::BenchmarkStatus::WARM_UP);
            ibmw::transport::Send(signal_publisher_, beginSignal);
            std::this_thread::sleep_for(WARM_UP_INTERVAL);
        }

        for (size_t ii = 0; ii < bench_plans_.size(); ++ii) {
            if (!run_flag_.load()) {
                break;
            }

            StartSinglePlan(ii, bench_plans_[ii]);

            std::this_thread::sleep_for(std::chrono::seconds(1));
        }

        MW_INFO("Bench completed.");
    } catch (const std::exception& e) {
        MW_ERROR("Exit MainLoop with exception, {}", e.what());
    }

    stop_sig_.set_value();
}

void BenchmarkPublisherModule::StartSinglePlan(uint32_t planId, BenchPlan plan)
{
    if (plan.mode == BenchPlan::PerfMod::kMultiTopic) {
        StartMultiTopicPlan(planId, plan);
    } else {
        StartParallelPlan(planId, plan);
    }
}

void BenchmarkPublisherModule::StartMultiTopicPlan(uint32_t planId, BenchPlan plan)
{
    // publish start signal
    example_ros2::msg::BenchmarkSignal beginSignal;
    beginSignal.set__status(example_ros2::msg::BenchmarkStatus::BEGIN);
    beginSignal.set__mode("multi-topic");
    beginSignal.set__bench_plan_id(planId);
    beginSignal.set__topic_number(plan.topic_number);
    beginSignal.set__parallel_number(1);
    beginSignal.set__send_num(plan.msg_count);
    beginSignal.set__message_size(plan.msg_size);
    beginSignal.set__send_frequency(plan.transport_frq);

    MW_INFO("Publish benchmark start signal, data: {}", example_ros2::msg::to_yaml(beginSignal));
    ibmw::transport::Send(signal_publisher_, beginSignal);

    std::this_thread::sleep_for(std::chrono::seconds(1));

    // publish topic
    std::vector<std::future<void>> futureVec;
    for (size_t ii = 0; ii < plan.topic_number; ++ii) {
        auto publishExecutor = executor_vec_[ii];
        auto publisher = publisher_vec_[ii];

        std::promise<void> taskPromise;
        futureVec.emplace_back(taskPromise.get_future());
        publishExecutor.Dispatch([this, publisher, plan, taskPromise{std::move(taskPromise)}]() mutable {
            example_ros2::msg::BenchmarkMessage msg;
            msg.set__data(GenerateRandomString(plan.msg_size));

            uint32_t sendCount = 0;

            uint32_t sleepNs = static_cast<uint32_t>(1000000000 / plan.transport_frq);
            auto curTp = std::chrono::steady_clock::now();

            for (; sendCount < plan.msg_count; ++sendCount) {
                if (!run_flag_.load()) [[unlikely]] {
                    break;
                }

                msg.set__seq(sendCount);
                msg.set__timestamp(ibmw::common::util::GetCurTimestampNs());

                ibmw::transport::Send(publisher, msg);

                curTp += std::chrono::nanoseconds(sleepNs);
                std::this_thread::sleep_until(curTp);
            }

            taskPromise.set_value();
        });
    }

    for (auto& fu : futureVec) {
        fu.wait();
    }

    std::this_thread::sleep_for(std::chrono::seconds(1));

    // publish end signal
    example_ros2::msg::BenchmarkSignal endSignal;
    endSignal.set__status(example_ros2::msg::BenchmarkStatus::END);
    endSignal.set__bench_plan_id(planId);

    MW_INFO("Publish benchmark end signal, data: {}", example_ros2::msg::to_yaml(endSignal));
    ibmw::transport::Send(signal_publisher_, endSignal);
}

void BenchmarkPublisherModule::StartParallelPlan(uint32_t planId, BenchPlan plan)
{
    // publish start signal
    example_ros2::msg::BenchmarkSignal beginSignal;
    beginSignal.set__status(example_ros2::msg::BenchmarkStatus::BEGIN);
    beginSignal.set__bench_plan_id(planId);
    beginSignal.set__mode("parallel");
    beginSignal.set__topic_number(1);
    beginSignal.set__parallel_number(plan.parallel_number);
    beginSignal.set__send_num(plan.msg_count);
    beginSignal.set__message_size(plan.msg_size);
    beginSignal.set__send_frequency(plan.transport_frq);

    MW_INFO("Publish benchmark start signal, data: {}", example_ros2::msg::to_yaml(beginSignal));
    ibmw::transport::Send(signal_publisher_, beginSignal);

    std::this_thread::sleep_for(std::chrono::seconds(1));

    // publish topic
    std::vector<std::future<void>> futureVec;
    std::vector<uint32_t> lastSendCounts = GenerateLastSendCounts(plan.msg_count, plan.parallel_number);

    for (size_t ii = 0; ii < plan.parallel_number; ++ii) {
        auto publishExecutor = executor_vec_[ii];
        auto publisher = publisher_vec_[0];

        std::promise<void> taskPromise;
        futureVec.emplace_back(taskPromise.get_future());
        publishExecutor.Dispatch(
            [this, publisher, plan, lastSendCounts, ii, taskPromise{std::move(taskPromise)}]() mutable {
                example_ros2::msg::BenchmarkMessage msg;
                msg.set__data(GenerateRandomString(plan.msg_size));

                uint32_t sendCount = 0;

                uint32_t sleepNs = static_cast<uint32_t>(1000000000 / plan.transport_frq);
                auto curTp = std::chrono::steady_clock::now();

                uint32_t messagesToSend = lastSendCounts[ii + 1] - lastSendCounts[ii];
                for (; sendCount < messagesToSend; ++sendCount) {
                    if (!run_flag_.load()) [[unlikely]] {
                        break;
                    }

                    msg.set__seq(lastSendCounts[ii] + sendCount);
                    msg.set__timestamp(ibmw::common::util::GetCurTimestampNs());

                    ibmw::transport::Send(publisher, msg);

                    curTp += std::chrono::nanoseconds(sleepNs);
                    std::this_thread::sleep_until(curTp);
                }

                taskPromise.set_value();
            });
    }

    for (auto& fu : futureVec) {
        fu.wait();
    }

    std::this_thread::sleep_for(std::chrono::seconds(1));

    // publish end signal
    example_ros2::msg::BenchmarkSignal endSignal;
    endSignal.set__status(example_ros2::msg::BenchmarkStatus::END);
    endSignal.set__bench_plan_id(planId);

    MW_INFO("Publish benchmark end signal, data: {}", example_ros2::msg::to_yaml(endSignal));
    ibmw::transport::Send(signal_publisher_, endSignal);
}

} // namespace ibmw::examples::cpp::ros2_chn::benchmark_publisher_module
