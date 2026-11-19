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

#pragma once
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>
namespace ibmw::abc {
constexpr char kLatencySchema[] = "mw_perf.latency.v1";
constexpr char kLatencyClockDomain[] = "producer_monotonic";
constexpr char kRos2PayloadType[] = "std_msgs/msg/UInt8MultiArray";
struct LatencyRecord {
    uint64_t seq;
    uint64_t send_ns;
    uint64_t receive_ns;
    uint64_t payload_bytes;
};
bool ParseProcStartTimeTicks(const std::string& stat, uint64_t* ticks);
bool ReadSelfStartTimeTicks(uint64_t* ticks);
std::string JsonString(const std::string& value);
bool WriteLatencyArtifact(std::ostream& out, const std::vector<LatencyRecord>& records, const std::string& run_id,
                          uint64_t producer_pid, uint64_t producer_start_time_ticks, const std::string& topic,
                          bool complete);
} // namespace ibmw::abc
