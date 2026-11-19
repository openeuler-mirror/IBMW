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
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include "base/benchmark_util.h"
#include "topology_artifact.h"
#include <std_msgs/msg/u_int8_multi_array.hpp>
namespace ibmw::topology {
constexpr size_t kBytes = 4096;
constexpr uint8_t kFill = 0xA5;
constexpr uint64_t kMagic = 0x544F504F4C4F4759ULL;
// Payload header: four uint64 fields (seq, send, relay, magic), then kFill bytes.
inline constexpr size_t FIELD_BYTES = sizeof(uint64_t);
inline constexpr size_t SEND_OFFSET = FIELD_BYTES;
inline constexpr size_t RELAY_OFFSET = SEND_OFFSET + FIELD_BYTES;
inline constexpr size_t MAGIC_OFFSET = RELAY_OFFSET + FIELD_BYTES;
inline constexpr size_t HEADER_BYTES = MAGIC_OFFSET + FIELD_BYTES;
inline void Make(std_msgs::msg::UInt8MultiArray& m, uint64_t seq, uint64_t send, uint64_t relay = 0)
{
    m.data.assign(kBytes, kFill);
    std::copy_n(reinterpret_cast<const uint8_t*>(&seq), FIELD_BYTES, m.data.data());
    std::copy_n(reinterpret_cast<const uint8_t*>(&send), FIELD_BYTES, m.data.data() + SEND_OFFSET);
    std::copy_n(reinterpret_cast<const uint8_t*>(&relay), FIELD_BYTES, m.data.data() + RELAY_OFFSET);
    std::copy_n(reinterpret_cast<const uint8_t*>(&kMagic), FIELD_BYTES, m.data.data() + MAGIC_OFFSET);
}
inline bool Decode(const std_msgs::msg::UInt8MultiArray& m, uint64_t* seq, uint64_t* send, uint64_t* relay)
{
    if (m.data.size() != kBytes) {
        return false;
    }
    for (size_t i = HEADER_BYTES; i < kBytes; i++) {
        if (m.data[i] != kFill) {
            return false;
        }
    }
    uint64_t magic = 0;
    std::copy_n(m.data.data(), FIELD_BYTES, reinterpret_cast<uint8_t*>(seq));
    std::copy_n(m.data.data() + SEND_OFFSET, FIELD_BYTES, reinterpret_cast<uint8_t*>(send));
    std::copy_n(m.data.data() + RELAY_OFFSET, FIELD_BYTES, reinterpret_cast<uint8_t*>(relay));
    std::copy_n(m.data.data() + MAGIC_OFFSET, FIELD_BYTES, reinterpret_cast<uint8_t*>(&magic));
    return magic == kMagic;
}
struct Options {
    std::string role;
    std::string sink_id;
    std::string config;
    std::string csv;
    std::string status;
    std::string jsonl;
    uint32_t hz = 100;
    uint32_t warmup = 50;
    uint32_t count = 3000;
};
inline bool Uint(const char* s, uint32_t* v, bool allowZero = false)
{
    try {
        size_t n = 0;
        auto x = std::stoul(s, &n);
        if (!*s || s[n] || (!allowZero && !x) || x > UINT32_MAX) {
            return false;
        }
        *v = x;
        return true;
    } catch (...) {
        return false;
    }
}
namespace parse_detail {
struct TextOption {
    const char* name;
    std::string Options::*field;
};
struct CountOption {
    const char* name;
    uint32_t Options::*field;
    bool allow_zero;
};
inline constexpr TextOption TEXT_OPTIONS[] = {
    {"--role", &Options::role}, {"--sink-id", &Options::sink_id}, {"--config", &Options::config},
    {"--csv", &Options::csv},   {"--status", &Options::status},   {"--jsonl", &Options::jsonl},
};
inline constexpr CountOption COUNT_OPTIONS[] = {
    {"--hz", &Options::hz, false},
    {"--warmup-messages", &Options::warmup, true},
    {"--message-count", &Options::count, false},
};
// Stores the value of one known option; false for an unknown option or a bad count.
inline bool ApplyOption(const std::string& a, const char* v, Options& o)
{
    for (const auto& option : TEXT_OPTIONS) {
        if (a == option.name) {
            o.*option.field = v;
            return true;
        }
    }
    for (const auto& option : COUNT_OPTIONS) {
        if (a == option.name) {
            return Uint(v, &(o.*option.field), option.allow_zero);
        }
    }
    return false;
}
} // namespace parse_detail
inline bool Parse(int ac, char** av, Options& o, bool dds)
{
    int i = 1;
    while (i < ac) {
        std::string a = av[i++];
        if (a == "--help" || i >= ac) {
            return false;
        }
        auto v = av[i++];
        if (!parse_detail::ApplyOption(a, v, o)) {
            return false;
        }
    }
    return (o.role == "source" || o.role == "relay" || (o.role == "sink" && (o.sink_id == "A" || o.sink_id == "B"))) &&
           (!dds || !o.config.empty());
}
inline bool Valid(const std_msgs::msg::UInt8MultiArray& m, uint64_t now, uint64_t* seq, uint64_t* send, uint64_t* relay)
{
    return Decode(m, seq, send, relay) && *send && *relay && *send <= *relay && *relay <= now;
}
} // namespace ibmw::topology
