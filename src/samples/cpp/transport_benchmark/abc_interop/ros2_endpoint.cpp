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
        if (a == "--topic") {
            o->topic = argv[i++];
        } else if (a == "--hz") {
            if (!Uint(argv[i++], &o->hz)) {
                return false;
            }
        } else if (a == "--warmup-messages") {
            if (!Uint(argv[i++], &o->warmup)) {
                return false;
            }
        } else if (a == "--message-count") {
            if (!Uint(argv[i++], &o->count)) {
                return false;
            }
        } else if (a == "--csv") {
            o->csv = argv[i++];
        } else if (a == "--status") {
            o->status = argv[i++];
        } else if (a == "--jsonl") {
            o->jsonl = argv[i++];
        } else if (a == "--role") {
            o->role = argv[i++];
        } else {
            return false;
        }
    }
    return o->role == "pub" || o->role == "sub";
}

void Usage(const char* p)
{
    std::cerr << "Usage: " << p << " --role pub|sub [--topic T] [--hz N] "
              << "[--warmup-messages N] [--message-count N] [--csv PATH] [--status PATH] [--jsonl PATH]\n";
}

void Put(std::vector<uint8_t>* data, uint64_t sendNs, uint64_t seq)
{
    data->assign(kPayloadBytes, kFillerMagic);
    std::copy_n(reinterpret_cast<const uint8_t*>(&sendNs), sizeof(sendNs), data->data());
    std::copy_n(reinterpret_cast<const uint8_t*>(&seq), sizeof(seq), data->data() + sizeof(sendNs));
}

int Run(const Options& o, int argc, char** argv)
{
    rclcpp::init(argc, argv);
    auto node = std::make_shared<rclcpp::Node>("ibmw_abc_ros2_endpoint");
    auto qos = rclcpp::QoS(rclcpp::KeepLast(8192)).reliable().durability_volatile();
    ibmw::common::util::LatencyStats stats("abc_ros2_4KB");
    stats.Reserve(o.count);
    uint64_t received = 0;
    uint64_t unique = 0;
    uint64_t duplicate = 0;
    uint64_t outOfOrder = 0;
    uint64_t invalidPayload = 0;
    uint64_t invalidTimestamp = 0;
    uint64_t lastSeq = 0;
    bool haveLast = false;
    std::vector<bool> seen(o.count, false);
    std::vector<ibmw::abc::LatencyRecord> latencyRecords(o.count);
    std::ofstream jsonl;
    std::string runId;
    uint64_t producerPid = 0;
    uint64_t producerStartTicks = 0;
    bool artifactReady = true;
    bool artifactOk = true;
    if (o.role == "sub" && !o.jsonl.empty()) {
        const char* run = std::getenv("MW_PERF_RUN_ID");
        const char* schema = std::getenv("MW_PERF_ARTIFACT_SCHEMA_VERSION");
        const char* producerPidEnv = std::getenv("MW_PERF_PRODUCER_PID");
        const char* producerStartTicksEnv = std::getenv("MW_PERF_PRODUCER_START_TIME_TICKS");
        runId = run ? run : "";
        artifactReady = !runId.empty() && schema && std::string(schema) == ibmw::abc::kLatencySchema &&
                        PositiveUint64(producerPidEnv, &producerPid) &&
                        PositiveUint64(producerStartTicksEnv, &producerStartTicks);
        jsonl.open(o.jsonl, std::ios::out | std::ios::trunc);
        artifactReady = artifactReady && static_cast<bool>(jsonl);
        if (!artifactReady) {
            std::cerr << "Failed to initialize strict latency artifact\n";
            rclcpp::shutdown();
        }
    }

    if (o.role == "sub") {
        auto sub = node->create_subscription<std_msgs::msg::UInt8MultiArray>(
            o.topic, qos,
            [&invalidPayload, &o, &received, &invalidTimestamp, &haveLast, &lastSeq, &outOfOrder, &seen, &duplicate,
             &stats, &latencyRecords, &unique](std_msgs::msg::UInt8MultiArray::ConstSharedPtr msg) {
                if (msg->data.size() != kPayloadBytes) {
                    ++invalidPayload;
                    return;
                }
                bool zeroFiller = true;
                bool magicFiller = true;
                for (size_t i = 16; i < msg->data.size(); ++i) {
                    zeroFiller = zeroFiller && msg->data[i] == 0;
                    magicFiller = magicFiller && msg->data[i] == kFillerMagic;
                }
                if (!zeroFiller && !magicFiller) {
                    ++invalidPayload;
                    return;
                }
                uint64_t sendNs = 0;
                uint64_t seq = 0;
                std::copy_n(msg->data.data(), sizeof(sendNs), reinterpret_cast<uint8_t*>(&sendNs));
                std::copy_n(msg->data.data() + sizeof(sendNs), sizeof(seq), reinterpret_cast<uint8_t*>(&seq));
                const auto now = ibmw::common::util::MonotonicNs();
                if (seq < o.warmup || seq >= static_cast<uint64_t>(o.warmup) + o.count) {
                    return;
                }
                ++received;
                if (sendNs == 0 || sendNs > now) {
                    ++invalidTimestamp;
                    return;
                }
                if (haveLast && seq <= lastSeq) {
                    ++outOfOrder;
                }
                lastSeq = seq;
                haveLast = true;
                const size_t index = static_cast<size_t>(seq - o.warmup);
                if (seen[index]) {
                    ++duplicate;
                    return;
                }
                seen[index] = true;
                stats.Add(now - sendNs);
                latencyRecords[index] = {seq, sendNs, now, msg->data.size()};
                unique = 0;
                for (bool value : seen) {
                    unique += value ? 1 : 0;
                }
                if (unique == o.count && o.jsonl.empty()) {
                    rclcpp::shutdown();
                }
            });
        (void)sub;
        rclcpp::spin(node);
    } else {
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
    if (o.role == "sub") {
        std::cout << stats.ToHumanString() << "\n";
        unique = 0;
        for (bool v : seen) {
            unique += v ? 1 : 0;
        }
        const uint64_t missing = o.count > unique ? o.count - unique : 0;
        const bool valid = unique == o.count && received == o.count && duplicate == 0 && outOfOrder == 0 &&
                           invalidPayload == 0 && invalidTimestamp == 0;
        if (!o.jsonl.empty() && artifactReady) {
            std::vector<ibmw::abc::LatencyRecord> records;
            records.reserve(unique);
            for (size_t i = 0; i < seen.size(); ++i) {
                if (seen[i]) {
                    records.push_back(latencyRecords[i]);
                }
            }
            artifactOk = ibmw::abc::WriteLatencyArtifact(jsonl, records, runId, producerPid, producerStartTicks,
                                                         o.topic, valid && records.size() == o.count);
            if (!artifactOk) {
                std::cerr << "Failed to finalize strict latency artifact\n";
            }
        }
        if (!o.status.empty()) {
            std::ofstream status(o.status, std::ios::trunc);
            status << "{\n  \"attempted_total\": " << (o.warmup + o.count) << ",\n  \"attempted_measured\": " << o.count
                   << ",\n  \"received_measured\": " << received << ",\n  \"unique_measured\": " << unique
                   << ",\n  \"missing\": " << missing << ",\n  \"duplicate\": " << duplicate
                   << ",\n  \"out_of_order\": " << outOfOrder << ",\n  \"invalid_payload\": " << invalidPayload
                   << ",\n  \"invalid_timestamp\": " << invalidTimestamp
                   << ",\n  \"valid\": " << (valid ? "true" : "false") << "\n}\n";
        }
        if (valid && !o.csv.empty()) {
            std::ofstream out(o.csv, std::ios::app);
            std::ifstream in(o.csv, std::ios::ate);
            if (in.tellg() == 0) {
                out << ibmw::common::util::LatencyStats::kCsvHeader;
            }
            stats.AppendCsvRow(out);
        }
    } else if (!o.status.empty()) {
        std::ofstream status(o.status, std::ios::trunc);
        status << "{\n  \"attempted_total\": " << (o.warmup + o.count) << ",\n  \"attempted_measured\": " << o.count
               << "\n}\n";
    }
    return (o.role == "sub" && !o.jsonl.empty() && (!artifactReady || !artifactOk)) ? 1 : 0;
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
