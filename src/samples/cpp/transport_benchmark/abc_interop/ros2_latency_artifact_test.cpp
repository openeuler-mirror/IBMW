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

#include "ros2_latency_artifact.h"
#include <cassert>
#include <sstream>
namespace {
// The stat line below has 18 zero fields between state and starttime (field 22).
constexpr int FIELDS_BEFORE_START_TIME = 18;
constexpr uint64_t START_TIME_TICKS = 98765;
constexpr uint64_t PRODUCER_PID = 42;
} // namespace
int main()
{
    uint64_t ticks = 0;
    std::string stat = "42 (worker name (aux)) S";
    for (int i = 0; i < FIELDS_BEFORE_START_TIME; ++i) {
        stat += " 0";
    }
    stat += " 98765";
    assert(ibmw::abc::ParseProcStartTimeTicks(stat, &ticks) && ticks == START_TIME_TICKS);
    assert(!ibmw::abc::ParseProcStartTimeTicks("broken", &ticks));
    std::ostringstream out;
    std::vector<ibmw::abc::LatencyRecord> records{{7, 10, 25, 4096}};
    assert(ibmw::abc::WriteLatencyArtifact(out, records, "run\n\"id", PRODUCER_PID, START_TIME_TICKS, "/topic", true));
    const std::string expected =
        "{\"schema\":\"mw_perf.latency.v1\",\"seq\":7,\"send_ns\":10,\"receive_ns\":25,"
        "\"latency_ns\":15,\"topic\":\"/topic\",\"type\":\"std_msgs/msg/UInt8MultiArray\","
        "\"payload_bytes\":4096,\"valid\":true}\n"
        "{\"schema\":\"mw_perf.latency.v1\",\"kind\":\"completion\",\"run_id\":\"run\\n\\\"id\","
        "\"producer_pid\":42,\"producer_start_time_ticks\":98765,\"record_count\":1,"
        "\"topic\":\"/topic\",\"type\":\"std_msgs/msg/UInt8MultiArray\",\"complete\":true,"
        "\"clock_domain\":\"producer_monotonic\"}\n";
    assert(out.str() == expected);
}
