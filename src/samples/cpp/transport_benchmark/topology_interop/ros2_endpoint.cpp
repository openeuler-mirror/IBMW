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

#include "topology_common.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/u_int8_multi_array.hpp"
using namespace std::chrono_literals;
namespace {
constexpr char kRaw[] = "/mw_perf/topology/raw";
constexpr char kDerived[] = "/mw_perf/topology/derived";
// Exit code of a command-line usage error.
constexpr int EXIT_CODE_USAGE = 2;
constexpr size_t QOS_DEPTH = 32;
// The relay waits for both sinks (A and B) before it starts forwarding.
constexpr size_t SINK_COUNT = 2;
constexpr std::chrono::seconds MATCH_TIMEOUT{10};
constexpr std::chrono::milliseconds MATCH_POLL_INTERVAL{10};
constexpr uint64_t NS_PER_SECOND = 1000000000ULL;
void Status(const ibmw::topology::Options& o, uint64_t received, uint64_t unique, uint64_t dup, uint64_t order,
            uint64_t bad, bool valid)
{
    if (o.status.empty()) {
        return;
    }
    std::ofstream f(o.status);
    f << "{\"schema\":\"mw_perf.topology.status.v1\",\"role\":\"" << o.role << "\",\"sink_id\":\"" << o.sink_id;
    f << "\",\"attempted_total\":" << o.warmup + o.count << ",\"attempted_measured\":" << o.count;
    f << ",\"received_measured\":" << received << ",\"unique_measured\":" << unique;
    f << ",\"missing\":" << o.count - std::min<uint64_t>(o.count, unique) << ",\"duplicate\":" << dup;
    f << ",\"out_of_order\":" << order << ",\"invalid_payload\":" << bad;
    f << ",\"invalid_timestamp\":0,\"valid\":" << (valid ? "true" : "false") << "}\n";
}
// Receive-side counters and samples of one sink.
struct SinkState {
    explicit SinkState(const ibmw::topology::Options& o) : stats("topology_ros2_" + o.sink_id), seen(o.count)
    {
        stats.Reserve(o.count);
        records.reserve(o.count);
    }

    ibmw::common::util::LatencyStats stats;
    std::vector<bool> seen;
    std::vector<ibmw::topology::Record> records;
    uint64_t received = 0;
    uint64_t unique = 0;
    uint64_t dup = 0;
    uint64_t order = 0;
    uint64_t bad = 0;
    uint64_t last = 0;
    bool have = false;
};
// Receive callback of a sink: validates and records one measured sample.
void OnSinkSample(const ibmw::topology::Options& o, SinkState& st, const std_msgs::msg::UInt8MultiArray& m)
{
    uint64_t seq = 0;
    uint64_t send = 0;
    uint64_t relay = 0;
    auto now = ibmw::common::util::MonotonicNs();
    if (!ibmw::topology::Valid(m, now, &seq, &send, &relay)) {
        st.bad++;
        return;
    }
    if (seq < o.warmup || seq >= o.warmup + o.count) {
        return;
    }
    st.received++;
    if (st.have && seq <= st.last) {
        st.order++;
    }
    st.last = seq;
    st.have = true;
    auto i = seq - o.warmup;
    if (st.seen[i]) {
        st.dup++;
        return;
    }
    st.seen[i] = true;
    st.unique++;
    st.stats.Add(now - send);
    st.records.push_back({seq, send, relay, now});
    if (st.unique == o.count) {
        rclcpp::shutdown();
    }
}
// Reads the producer pid and start ticks from the environment; on a bad value
// they stay 0, so WriteArtifact fails and the run is reported invalid.
void ReadProducerIdentity(uint64_t* pid, uint64_t* ticks)
{
    const char *ep = getenv("MW_PERF_PRODUCER_PID"), *et = getenv("MW_PERF_PRODUCER_START_TIME_TICKS");
    try {
        if (ep) {
            *pid = std::stoull(ep);
        }
        if (et) {
            *ticks = std::stoull(et);
        }
    } catch (const std::exception& x) {
        std::cerr << "invalid MW_PERF_PRODUCER_* value: " << x.what() << "\n";
    }
}
void AppendCsv(const ibmw::topology::Options& o, ibmw::common::util::LatencyStats& stats)
{
    std::ofstream f(o.csv, std::ios::app);
    std::ifstream e(o.csv, std::ios::ate);
    if (!e || e.tellg() == 0) {
        f << ibmw::common::util::LatencyStats::kCsvHeader;
    }
    stats.AppendCsvRow(f);
}
int Sink(const ibmw::topology::Options& o, std::shared_ptr<rclcpp::Node> n,
         rclcpp::Subscription<std_msgs::msg::UInt8MultiArray>::SharedPtr* keep)
{
    auto qos = rclcpp::QoS(rclcpp::KeepLast(QOS_DEPTH)).reliable().durability_volatile();
    SinkState st(o);
    auto sub = n->create_subscription<std_msgs::msg::UInt8MultiArray>(
        kDerived, qos, [&o, &st](std_msgs::msg::UInt8MultiArray::ConstSharedPtr m) { OnSinkSample(o, st, *m); });
    *keep = sub;
    rclcpp::spin(n);
    uint64_t pid = 0;
    uint64_t ticks = 0;
    ReadProducerIdentity(&pid, &ticks);
    const char* run = getenv("MW_PERF_RUN_ID");
    bool valid = st.unique == o.count && st.received == o.count && !st.dup && !st.order && !st.bad;
    std::ofstream jf;
    if (!o.jsonl.empty()) {
        jf.open(o.jsonl);
    }
    bool artifact = o.jsonl.empty() || ibmw::topology::WriteArtifact(jf, st.records, run ? run : "", "ROS2", "sink",
                                                                     o.sink_id, pid, ticks, kDerived, valid);
    Status(o, st.received, st.unique, st.dup, st.order, st.bad, valid && artifact);
    if (valid && !o.csv.empty()) {
        AppendCsv(o, st.stats);
    }
    return valid && artifact ? 0 : 1;
}
int RunRelay(const std::shared_ptr<rclcpp::Node>& n, const rclcpp::QoS& qos)
{
    auto pub = n->create_publisher<std_msgs::msg::UInt8MultiArray>(kDerived, qos);
    auto sub = n->create_subscription<std_msgs::msg::UInt8MultiArray>(
        kRaw, qos, [pub](std_msgs::msg::UInt8MultiArray::ConstSharedPtr in) {
            uint64_t s;
            uint64_t t;
            uint64_t r;
            if (ibmw::topology::Decode(*in, &s, &t, &r)) {
                auto out = *in;
                r = ibmw::common::util::MonotonicNs();
                std::copy_n(reinterpret_cast<const uint8_t*>(&r), ibmw::topology::FIELD_BYTES,
                            out.data.data() + ibmw::topology::RELAY_OFFSET);
                pub->publish(out);
            }
        });
    (void)sub;
    auto deadline = std::chrono::steady_clock::now() + MATCH_TIMEOUT;
    while (rclcpp::ok() && pub->get_subscription_count() < SINK_COUNT && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(MATCH_POLL_INTERVAL);
    }
    if (pub->get_subscription_count() < SINK_COUNT) {
        std::cerr << "relay match timeout\n";
        rclcpp::shutdown();
        return 1;
    }
    rclcpp::spin(n);
    rclcpp::shutdown();
    return 0;
}
int RunSource(const ibmw::topology::Options& o, const std::shared_ptr<rclcpp::Node>& n, const rclcpp::QoS& qos)
{
    auto pub = n->create_publisher<std_msgs::msg::UInt8MultiArray>(kRaw, qos);
    auto deadline = std::chrono::steady_clock::now() + MATCH_TIMEOUT;
    while (rclcpp::ok() && pub->get_subscription_count() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(MATCH_POLL_INTERVAL);
    }
    if (pub->get_subscription_count() == 0) {
        std::cerr << "source match timeout\n";
        rclcpp::shutdown();
        return 1;
    }
    auto next = std::chrono::steady_clock::now();
    auto period = std::chrono::nanoseconds(NS_PER_SECOND / o.hz);
    for (uint64_t s = 0; rclcpp::ok() && s < o.warmup + o.count; s++) {
        std_msgs::msg::UInt8MultiArray m;
        ibmw::topology::Make(m, s, ibmw::common::util::MonotonicNs());
        pub->publish(m);
        next += period;
        std::this_thread::sleep_until(next);
    }
    Status(o, 0, 0, 0, 0, 0, true);
    rclcpp::shutdown();
    return 0;
}
} // namespace
int main(int argc, char** argv)
{
    ibmw::topology::Options o;
    if (!ibmw::topology::Parse(argc, argv, o, false)) {
        std::cerr << "usage: --role source|relay|sink --sink-id A|B [--csv PATH --status PATH --jsonl "
                     "PATH --hz N --warmup-messages N --message-count N]\n";
        return EXIT_CODE_USAGE;
    }
    rclcpp::init(argc, argv);
    auto n = std::make_shared<rclcpp::Node>("ibmw_topology_ros2_endpoint");
    auto qos = rclcpp::QoS(rclcpp::KeepLast(QOS_DEPTH)).reliable().durability_volatile();
    if (o.role == "sink") {
        rclcpp::Subscription<std_msgs::msg::UInt8MultiArray>::SharedPtr keep;
        int r = Sink(o, n, &keep);
        rclcpp::shutdown();
        return r;
    }
    if (o.role == "relay") {
        return RunRelay(n, qos);
    }
    return RunSource(o, n, qos);
}
