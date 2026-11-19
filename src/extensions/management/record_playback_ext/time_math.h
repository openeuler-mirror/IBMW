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
#include <limits>

namespace ibmw::extensions::record_playback_extension {

// Durations come from RPC requests and configuration, so timestamp arithmetic
// clamps to [0, UINT64_MAX] instead of wrapping.
inline constexpr uint64_t kMaxTimestampNs = std::numeric_limits<uint64_t>::max();

constexpr uint64_t SecondsToNsSaturated(uint64_t seconds)
{
    constexpr uint64_t kNsPerSecond = 1000000000;
    return seconds > kMaxTimestampNs / kNsPerSecond ? kMaxTimestampNs : seconds * kNsPerSecond;
}

constexpr uint64_t AddSaturated(uint64_t a, uint64_t b)
{
    return b > kMaxTimestampNs - a ? kMaxTimestampNs : a + b;
}

constexpr uint64_t SubSaturated(uint64_t a, uint64_t b)
{
    return b > a ? 0 : a - b;
}

} // namespace ibmw::extensions::record_playback_extension
