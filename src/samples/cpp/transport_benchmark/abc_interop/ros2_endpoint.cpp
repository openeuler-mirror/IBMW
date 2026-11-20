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
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "base/benchmark_util.h"
#include "ros2_latency_artifact.h"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/u_int8_multi_array.hpp"

namespace {
constexpr uint64_t DECIMAL_BASE = 10;
// Exit code of a command-line usage error.
constexpr int EXIT_CODE_USAGE = 2;
constexpr std::chrono::milliseconds MATCH_POLL_INTERVAL{10};
constexpr size_t kPayloadBytes = 4096;
constexpr uint8_t kFillerMagic = 0xA5;
constexpr char kDefaultTopic[] = "/mw_perf/payload_4kb";

struct Options {
    std::string topic{kDefaultTopic};
    uint32_t hz{100};
    uint32_t warmup{50};
    uint32_t count{3000};
    std::string csv;
    std::string status;
    std::string jsonl;
    std::string role;
};

bool Uint(const char* text, uint32_t* value)
{
    try {
        size_t used = 0;
        auto parsed = std::stoul(text, &used);
        if (used != std::strlen(text) || parsed == 0 || parsed > UINT32_MAX) {
            return false;
        }
        *value = static_cast<uint32_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool PositiveUint64(const char* text, uint64_t* value)
{
    if (text == nullptr || *text == '\0') {
        return false;
    }
    uint64_t parsed = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(*p - '0');
        if (parsed > (std::numeric_limits<uint64_t>::max() - digit) / DECIMAL_BASE) {
            return false;
        }
        parsed = parsed * DECIMAL_BASE + digit;
    }
    if (parsed == 0) {
        return false;
    }
    *value = parsed;
    return true;
}

struct TextOption {
    const char* name;
    std::string Options::*field;
};

struct CountOption {
    const char* name;
    uint32_t Options::*field;
};

const TextOption TEXT_OPTIONS[] = {
    {"--topic", &Options::topic}, {"--csv", &Options::csv},   {"--status", &Options::status},
    {"--jsonl", &Options::jsonl}, {"--role", &Options::role},
};

const CountOption COUNT_OPTIONS[] = {
    {"--hz", &Options::hz},
    {"--warmup-messages", &Options::warmup},
    {"--message-count", &Options::count},
};

// Stores the value of one known option; false for an unknown option or a bad count.
bool ApplyOption(const std::string& arg, const char* value, Options* o)
{
    for (const auto& option : TEXT_OPTIONS) {
        if (arg == option.name) {
            o->*option.field = value;
            return true;
        }
    }
    for (const auto& option : COUNT_OPTIONS) {
        if (arg == option.name) {
            return Uint(value, &(o->*option.field));
        }
    }
    return false;
}

bool Parse(int argc, char** argv, Options* o)
{
    int i = 1;
    while (i < argc) {
        const std::string a(argv[i++]);
        if (a == "--help" || a == "-h") {
            return false;
        }
        if (i >= argc) {
            return false;
        }
        if (!ApplyOption(a, argv[i++], o)) {
            return false;
        }
    }
    return o->role == "pub" || o->role == "sub";
}

void Usage(const char* p)
{
    std::cerr << "Usage: " << p;
    std::cerr << " --role pub|sub [--topic T] [--hz N] "
                 "[--warmup-messages N] [--message-count N] [--csv PATH] [--status PATH] [--jsonl PATH]\n";
}

void Put(std::vector<uint8_t>* data, uint64_t sendNs, uint64_t seq)
{
    data->assign(kPayloadBytes, kFillerMagic);
    std::copy_n(reinterpret_cast<const uint8_t*>(&sendNs), sizeof(sendNs), data->data());
    std::copy_n(reinterpret_cast<const uint8_t*>(&seq), sizeof(seq), data->data() + sizeof(sendNs));
}

// Receive-side counters, samples and latency artifact of the subscriber role.
struct SubscriberState {
    explicit SubscriberState(uint32_t count) : stats("abc_ros2_4KB")
    {
        stats.Reserve(count);
        seen.assign(count, false);
        latency_records.resize(count);
    }

    ibmw::common::util::LatencyStats stats;
    uint64_t received = 0;
    uint64_t unique = 0;
    uint64_t duplicate = 0;
    uint64_t out_of_order = 0;
    uint64_t invalid_payload = 0;
    uint64_t invalid_timestamp = 0;
    uint64_t last_seq = 0;
    bool have_last = false;
    std::vector<bool> seen;
    std::vector<ibmw::abc::LatencyRecord> latency_records;
    std::ofstream jsonl;
    std::string run_id;
    uint64_t producer_pid = 0;
    uint64_t producer_start_ticks = 0;
    bool artifact_ready = true;
    bool artifact_ok = true;
};

void InitArtifact(const Options& o, SubscriberState* st)
{
    const char* run = std::getenv("MW_PERF_RUN_ID");
    const char* schema = std::getenv("MW_PERF_ARTIFACT_SCHEMA_VERSION");
    const char* producerPidEnv = std::getenv("MW_PERF_PRODUCER_PID");
    const char* producerStartTicksEnv = std::getenv("MW_PERF_PRODUCER_START_TIME_TICKS");
    st->run_id = run ? run : "";
    st->artifact_ready = !st->run_id.empty() && schema && std::string(schema) == ibmw::abc::kLatencySchema &&
                         PositiveUint64(producerPidEnv, &st->producer_pid) &&
                         PositiveUint64(producerStartTicksEnv, &st->producer_start_ticks);
    st->jsonl.open(o.jsonl, std::ios::out | std::ios::trunc);
    st->artifact_ready = st->artifact_ready && static_cast<bool>(st->jsonl);
    if (!st->artifact_ready) {
        std::cerr << "Failed to initialize strict latency artifact\n";
        rclcpp::shutdown();
    }
}

// True for a 4 KB payload whose filler after the 16-byte header is all zero or all filler magic.
bool HasValidPayload(const std_msgs::msg::UInt8MultiArray& msg)
{
    if (msg.data.size() != kPayloadBytes) {
        return false;
    }
    bool zeroFiller = true;
    bool magicFiller = true;
    for (size_t i = 16; i < msg.data.size(); ++i) {
        zeroFiller = zeroFiller && msg.data[i] == 0;
        magicFiller = magicFiller && msg.data[i] == kFillerMagic;
    }
    return zeroFiller || magicFiller;
}

uint64_t CountSeen(const std::vector<bool>& seen)
{
    uint64_t unique = 0;
    for (bool value : seen) {
        unique += value ? 1 : 0;
    }
    return unique;
}

// Receive callback: validates and records one measured sample.
void OnSample(const Options& o, SubscriberState* st, const std_msgs::msg::UInt8MultiArray& msg)
{
    if (!HasValidPayload(msg)) {
        ++st->invalid_payload;
        return;
    }
    uint64_t sendNs = 0;
    uint64_t seq = 0;
    std::copy_n(msg.data.data(), sizeof(sendNs), reinterpret_cast<uint8_t*>(&sendNs));
    std::copy_n(msg.data.data() + sizeof(sendNs), sizeof(seq), reinterpret_cast<uint8_t*>(&seq));
    const auto now = ibmw::common::util::MonotonicNs();
    if (seq < o.warmup || seq >= static_cast<uint64_t>(o.warmup) + o.count) {
        return;
    }
    ++st->received;
    if (sendNs == 0 || sendNs > now) {
        ++st->invalid_timestamp;
        return;
    }
    if (st->have_last && seq <= st->last_seq) {
        ++st->out_of_order;
    }
    st->last_seq = seq;
    st->have_last = true;
    const size_t index = static_cast<size_t>(seq - o.warmup);
    if (st->seen[index]) {
        ++st->duplicate;
        return;
    }
    st->seen[index] = true;
    st->stats.Add(now - sendNs);
    st->latency_records[index] = {seq, sendNs, now, msg.data.size()};
    st->unique = CountSeen(st->seen);
    if (st->unique == o.count && o.jsonl.empty()) {
        rclcpp::shutdown();
    }
}

void RunPublisher(const Options& o, const std::shared_ptr<rclcpp::Node>& node, const rclcpp::QoS& qos)
{
    auto pub = node->create_publisher<std_msgs::msg::UInt8MultiArray>(o.topic, qos);
    while (rclcpp::ok() && pub->get_subscription_count() == 0) {
        std::this_thread::sleep_for(MATCH_POLL_INTERVAL);
    }
    const auto period = std::chrono::nanoseconds(1'000'000'000ULL / o.hz);
    auto next = std::chrono::steady_clock::now();
    for (uint64_t seq = 0; rclcpp::ok() && seq < o.warmup + o.count; ++seq) {
        std_msgs::msg::UInt8MultiArray msg;
        Put(&msg.data, ibmw::common::util::MonotonicNs(), seq);
        pub->publish(msg);
        next += period;
        std::this_thread::sleep_until(next);
    }
    rclcpp::shutdown();
}

void WriteArtifact(const Options& o, SubscriberState* st, bool valid)
{
    std::vector<ibmw::abc::LatencyRecord> records;
    records.reserve(st->unique);
    for (size_t i = 0; i < st->seen.size(); ++i) {
        if (st->seen[i]) {
            records.push_back(st->latency_records[i]);
        }
    }
    st->artifact_ok =
        ibmw::abc::WriteLatencyArtifact(st->jsonl, records, st->run_id, st->producer_pid, st->producer_start_ticks,
                                        o.topic, valid && records.size() == o.count);
    if (!st->artifact_ok) {
        std::cerr << "Failed to finalize strict latency artifact\n";
    }
}

void WriteSubscriberStatus(const Options& o, const SubscriberState& st, bool valid)
{
    const uint64_t missing = o.count > st.unique ? o.count - st.unique : 0;
    std::ofstream status(o.status, std::ios::trunc);
    status << "{\n  \"attempted_total\": " << (o.warmup + o.count) << ",\n  \"attempted_measured\": " << o.count;
    status << ",\n  \"received_measured\": " << st.received << ",\n  \"unique_measured\": " << st.unique;
    status << ",\n  \"missing\": " << missing << ",\n  \"duplicate\": " << st.duplicate;
    status << ",\n  \"out_of_order\": " << st.out_of_order << ",\n  \"invalid_payload\": " << st.invalid_payload;
    status << ",\n  \"invalid_timestamp\": " << st.invalid_timestamp;
    status << ",\n  \"valid\": " << (valid ? "true" : "false");
    status << "\n}\n";
}

void ReportSubscriber(const Options& o, SubscriberState* st)
{
    std::cout << st->stats.ToHumanString() << "\n";
    st->unique = CountSeen(st->seen);
    const bool valid = st->unique == o.count && st->received == o.count && st->duplicate == 0 &&
                       st->out_of_order == 0 && st->invalid_payload == 0 && st->invalid_timestamp == 0;
    if (!o.jsonl.empty() && st->artifact_ready) {
        WriteArtifact(o, st, valid);
    }
    if (!o.status.empty()) {
        WriteSubscriberStatus(o, *st, valid);
    }
    if (valid && !o.csv.empty()) {
        std::ofstream out(o.csv, std::ios::app);
        std::ifstream in(o.csv, std::ios::ate);
        if (in.tellg() == 0) {
            out << ibmw::common::util::LatencyStats::kCsvHeader;
        }
        st->stats.AppendCsvRow(out);
    }
}

int Run(const Options& o, int argc, char** argv)
{
    rclcpp::init(argc, argv);
    auto node = std::make_shared<rclcpp::Node>("ibmw_abc_ros2_endpoint");
    auto qos = rclcpp::QoS(rclcpp::KeepLast(8192)).reliable().durability_volatile();
    SubscriberState state(o.count);
    if (o.role == "sub" && !o.jsonl.empty()) {
        InitArtifact(o, &state);
    }

    if (o.role == "sub") {
        auto sub = node->create_subscription<std_msgs::msg::UInt8MultiArray>(
            o.topic, qos,
            [&o, &state](std_msgs::msg::UInt8MultiArray::ConstSharedPtr msg) { OnSample(o, &state, *msg); });
        (void)sub;
        rclcpp::spin(node);
    } else {
        RunPublisher(o, node, qos);
    }
    if (o.role == "sub") {
        ReportSubscriber(o, &state);
    } else if (!o.status.empty()) {
        std::ofstream status(o.status, std::ios::trunc);
        status << "{\n  \"attempted_total\": " << (o.warmup + o.count) << ",\n  \"attempted_measured\": " << o.count;
        status << "\n}\n";
    }
    return (o.role == "sub" && !o.jsonl.empty() && (!state.artifact_ready || !state.artifact_ok)) ? 1 : 0;
}
} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (!Parse(argc, argv, &o)) {
        Usage(argv[0]);
        return EXIT_CODE_USAGE;
    }
    return Run(o, argc, argv);
}
