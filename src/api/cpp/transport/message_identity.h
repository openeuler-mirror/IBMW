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
#include <functional>
#include <string>

namespace ibmw::transport {

struct MessageIdentity {
    std::string source_id;
    std::string publisher_id;
    uint64_t sequence = 0;

    bool operator==(const MessageIdentity&) const = default;

    bool IsValid() const noexcept { return !source_id.empty() && !publisher_id.empty(); }
};

struct MessageIdentityHash {
    // hash_combine mixing terms: 32-bit golden-ratio constant and the shift amounts.
    static constexpr size_t HASH_GOLDEN_RATIO = 0x9e3779b9;
    static constexpr int HASH_LEFT_SHIFT = 6;
    static constexpr int HASH_RIGHT_SHIFT = 2;

    size_t operator()(const MessageIdentity& identity) const noexcept
    {
        const size_t source_hash = std::hash<std::string>{}(identity.source_id);
        const size_t publisher_hash = std::hash<std::string>{}(identity.publisher_id);
        const size_t sequence_hash = std::hash<uint64_t>{}(identity.sequence);
        size_t result = source_hash;
        result ^= publisher_hash + HASH_GOLDEN_RATIO + (result << HASH_LEFT_SHIFT) + (result >> HASH_RIGHT_SHIFT);
        result ^= sequence_hash + HASH_GOLDEN_RATIO + (result << HASH_LEFT_SHIFT) + (result >> HASH_RIGHT_SHIFT);
        return result;
    }
};

} // namespace ibmw::transport
