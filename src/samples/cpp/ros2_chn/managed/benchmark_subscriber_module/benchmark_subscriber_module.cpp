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
#include <iomanip>
#include <limits>
#include <numeric>

#include "type_support/ros2/ros2_transport.h"
#include "benchmark_subscriber_module/benchmark_subscriber_module.h"
#include "base/format.h"
#include "base/string_util.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::ros2_chn::benchmark_subscriber_module {

namespace {
constexpr double NS_PER_US = 1000.0;
} // namespace

bool BenchmarkSubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    try {
        // Read cfg
        auto filePath = core_.GetConfigurator().GetConfigFilePath();
        if (!filePath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
            max_topic_number_ = cfgNode["max_topic_number"].as<uint32_t>();
        }

        // Subscribe
        signal_subscriber_ = core_.GetTransport().GetSubscriber("benchmark_signal");
        MW_REQUIRE(signal_subscriber_, "Get subscriber for topic 'benchmark_signal' failed.");

        bool ret = ibmw::transport::OnMessage<example_ros2::msg::BenchmarkSignal>(
            signal_subscriber_,
            std::bind(&BenchmarkSubscriberModule::BenchmarkSignalHandle, this, std::placeholders::_1));
        MW_REQUIRE(ret, "Subscribe failed.");

        for (uint32_t ii = 0; ii < max_topic_number_; ++ii) {
            auto topicName = "test_topic_" + std::to_string(ii);

            topic_record_vec_.emplace_back(TopicRecord{.topic_name = topicName});

            auto subscriber = core_.GetTransport().GetSubscriber(topicName);
            MW_REQUIRE(subscriber, "Get subscriber for topic '{}' failed.", topicName);

            bool ret = ibmw::transport::OnMessage<example_ros2::msg::BenchmarkMessage>(
                subscriber, [this, ii](const std::shared_ptr<const example_ros2::msg::BenchmarkMessage>& data) {
                    BenchmarkMessageHandle(ii, data);
                });
            MW_REQUIRE(ret, "Subscribe failed.");

            subscribers_.emplace_back(subscriber);
        }
    } catch (const std::exception& e) {
        MW_ERROR("Init failed, {}", e.what());
        return false;
    }

    MW_INFO("Setup succeeded.");

    return true;
}

bool BenchmarkSubscriberModule::Run()
{
    return true;
}

void BenchmarkSubscriberModule::Stop() {}

void BenchmarkSubscriberModule::BenchmarkSignalHandle(
    const std::shared_ptr<const example_ros2::msg::BenchmarkSignal>& data)
{
    MW_INFO("Receive new signal data: {}", example_ros2::msg::to_yaml(*data));

    try {
        if (data->status == example_ros2::msg::BenchmarkStatus::BEGIN) {
            MW_REQUIRE(std::atomic_exchange(&run_state_, State::kRunning) == State::kReadyToRun, "Invalid state!");

            cur_bench_mode_ = data->mode;
            cur_bench_plan_id_ = data->bench_plan_id;
            cur_bench_topic_number_ = data->topic_number;
            cur_bench_parallel_number_ = data->parallel_number;
            cur_bench_expect_send_num_ = data->send_num;
            cur_bench_message_size_ = data->message_size;
            cur_bench_send_frequency_ = data->send_frequency;

            MW_REQUIRE(cur_bench_topic_number_ <= max_topic_number_,
                       "Topic num({}) is greater than max topic number({})", cur_bench_topic_number_,
                       max_topic_number_);

            for (size_t ii = 0; ii < cur_bench_topic_number_; ++ii) {
                topic_record_vec_[ii].msg_record_vec.clear();
                topic_record_vec_[ii].msg_record_vec.resize(cur_bench_expect_send_num_);
            }
        } else if (data->status == example_ros2::msg::BenchmarkStatus::END) {
            MW_REQUIRE(std::atomic_exchange(&run_state_, State::kEvaluating) == State::kRunning, "Invalid state!");

            Evaluate();

            MW_REQUIRE(std::atomic_exchange(&run_state_, State::kReadyToRun) == State::kEvaluating, "Invalid state!");
        }
    } catch (const std::exception& e) {
        MW_ERROR("Exception, {}", e.what());
    }
}

void BenchmarkSubscriberModule::BenchmarkMessageHandle(
    uint32_t topicIndex, const std::shared_ptr<const example_ros2::msg::BenchmarkMessage>& data)
{
    auto recvTimestamp = ibmw::common::util::GetCurTimestampNs();

    auto& topicRecord = topic_record_vec_[topicIndex];

    if (run_state_.load() != State::kRunning) [[unlikely]] {
        MW_WARN("Topic '{}' is end bench.", topicRecord.topic_name);
        return;
    }

    auto dataSize = static_cast<uint32_t>(data->data.size());
    if (dataSize != cur_bench_message_size_) [[unlikely]] {
        MW_WARN("Topic '{}' get error data size {}, expect {}.", topicRecord.topic_name, dataSize,
                cur_bench_message_size_);
        return;
    }

    auto seq = data->seq;

    auto& msgRecordVec = topicRecord.msg_record_vec;

    if (seq >= msgRecordVec.size()) [[unlikely]] {
        MW_WARN("Invalid seq {}, Topic '{}'.", seq, topicRecord.topic_name);
        return;
    }

    auto& msgRecord = msgRecordVec[seq];

    msgRecord.recv = true;
    msgRecord.send_timestamp = data->timestamp;
    msgRecord.recv_timestamp = recvTimestamp;
}

uint64_t BenchmarkSubscriberModule::CollectLatencies(std::vector<uint32_t>& statisticsArray) const
{
    uint64_t sumLatency = 0;

    for (size_t ii = 0; ii < cur_bench_topic_number_; ++ii) {
        for (const auto& msgRecord : topic_record_vec_[ii].msg_record_vec) {
            if (!msgRecord.recv) [[unlikely]] {
                continue;
            }

            uint32_t latency = 0;
            if (msgRecord.recv_timestamp < msgRecord.send_timestamp) [[unlikely]] {
                MW_WARN("Invalid timestamp, recv timestamp: {}, send timestamp: {}", msgRecord.recv_timestamp,
                        msgRecord.send_timestamp);
            } else {
                latency = static_cast<uint32_t>(msgRecord.recv_timestamp - msgRecord.send_timestamp);
            }

            sumLatency += latency;
            statisticsArray.emplace_back(latency);
        }
    }

    return sumLatency;
}

void BenchmarkSubscriberModule::Evaluate() const
{
    MW_INFO("Benchmark plan {} completed, evaluate...", cur_bench_plan_id_);

    size_t sendCount = cur_bench_expect_send_num_ * cur_bench_topic_number_;

    std::vector<uint32_t> statisticsArray;
    statisticsArray.reserve(sendCount);

    uint64_t sumLatency = CollectLatencies(statisticsArray);

    size_t recvCount = statisticsArray.size();

    double lossRate = static_cast<double>(sendCount - recvCount) / sendCount * 100.0;

    std::sort(statisticsArray.begin(), statisticsArray.end());

    uint32_t minLatency = statisticsArray.front();
    uint32_t maxLatency = statisticsArray.back();

    uint32_t p90Latency = statisticsArray[static_cast<size_t>(recvCount * 0.9)];
    uint32_t p99Latency = statisticsArray[static_cast<size_t>(recvCount * 0.99)];
    uint32_t p999Latency = statisticsArray[static_cast<size_t>(recvCount * 0.999)];

    uint32_t avgLatency = sumLatency / recvCount;

    MW_INFO(R"str(Benchmark plan {} completed, report:
mode: {}
frequency: {} hz
topic number: {}
parallel number: {}
msg size: {} bytes
msg count per topic: {}
send count : {}
recv count: {}
loss rate: {} %
min latency: {} us
max latency: {} us
avg latency: {} us
p90 latency: {} us
p99 latency: {} us
p999 latency: {} us
)str",
            cur_bench_plan_id_, cur_bench_mode_, cur_bench_send_frequency_, cur_bench_topic_number_,
            cur_bench_parallel_number_, cur_bench_message_size_, cur_bench_expect_send_num_, sendCount, recvCount,
            lossRate, minLatency / NS_PER_US, maxLatency / NS_PER_US, avgLatency / NS_PER_US, p90Latency / NS_PER_US,
            p99Latency / NS_PER_US, p999Latency / NS_PER_US);
}

} // namespace ibmw::examples::cpp::ros2_chn::benchmark_subscriber_module
