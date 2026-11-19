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
namespace ibmw::topology {
constexpr char kSchema[] = "mw_perf.topology.v1";
constexpr char kType[] = "std_msgs/msg/UInt8MultiArray";
struct Record {
    uint64_t seq;
    uint64_t origin_send_ns;
    uint64_t relay_receive_ns;
    uint64_t receive_ns;
};
bool ReadSelfStartTicks(uint64_t* ticks);
std::string Json(const std::string& value);
bool WriteArtifact(std::ostream& out, const std::vector<Record>& rs, const std::string& run_id, const std::string& lane,
                   const std::string& role, const std::string& sink_id, uint64_t pid, uint64_t ticks,
                   const std::string& topic, bool complete);
} // namespace ibmw::topology
