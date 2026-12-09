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

// IBMW framing for serialized messages carried in a dma_broker chunk.
//
// Byte layout is identical to the iceoryx driver's standard transport URL so
// that a typed IBMW message looks the same on every SHM backend:
//
//   packageSize(u32) | ser_type_len(u8) ser_type |
//   ctx_num(u8)   | (key_len(u16) key | val_len(u16) val)*ctx_num |
//   user_payload
//
// packageSize is the total framed size (header + payload). Integers are in host
// byte order; dma_broker is a single-host transport.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ibmw::extensions::dma_broker_extension::internal {

using CtxMetaKv = std::vector<std::pair<std::string_view, std::string_view>>;

inline size_t ComputeFrameHeaderSize(std::string_view serializationType, const CtxMetaKv& kv) noexcept
{
    if (serializationType.size() > std::numeric_limits<uint8_t>::max() ||
        kv.size() > std::numeric_limits<uint8_t>::max()) {
        return 0;
    }
    size_t size = sizeof(uint32_t) + 1 + serializationType.size() + 1;
    for (const auto& [key, val] : kv) {
        if (key.size() > std::numeric_limits<uint16_t>::max() || val.size() > std::numeric_limits<uint16_t>::max()) {
            return 0;
        }
        size += 2 + key.size() + 2 + val.size();
    }
    return size;
}

// Writes the header into `buffer`. Returns the header size on success, 0 on
// any precondition failure.
inline size_t EncodeFrameHeader(void* buffer, size_t bufferSize, uint32_t totalSize, std::string_view serializationType,
                                const CtxMetaKv& kv) noexcept
{
    const size_t headerSize = ComputeFrameHeaderSize(serializationType, kv);
    if (headerSize == 0 || buffer == nullptr || bufferSize < headerSize || totalSize < headerSize) {
        return 0;
    }
    auto* cur = static_cast<uint8_t*>(buffer);
    std::memcpy(cur, &totalSize, sizeof(totalSize));
    cur += sizeof(totalSize);
    *cur++ = static_cast<uint8_t>(serializationType.size());
    std::memcpy(cur, serializationType.data(), serializationType.size());
    cur += serializationType.size();
    *cur++ = static_cast<uint8_t>(kv.size());
    for (const auto& [key, val] : kv) {
        for (std::string_view s : {key, val}) {
            const auto len = static_cast<uint16_t>(s.size());
            std::memcpy(cur, &len, sizeof(len));
            cur += sizeof(len);
            std::memcpy(cur, s.data(), s.size());
            cur += s.size();
        }
    }
    return headerSize;
}

struct DecodedFrame {
    std::string_view serializationType;
    CtxMetaKv ctxMeta;
    const uint8_t* payload = nullptr;
    size_t payloadSize = 0;
};

template <typename Take>
inline bool ReadContextField(Take& take, std::string_view& part) noexcept
{
    const uint8_t* len16 = take(sizeof(uint16_t));
    if (len16 == nullptr) {
        return false;
    }
    uint16_t len = 0;
    std::memcpy(&len, len16, sizeof(len));
    const uint8_t* s = take(len);
    if (s == nullptr) {
        return false;
    }
    part = std::string_view(reinterpret_cast<const char*>(s), len);
    return true;
}

// Parses a framed chunk. Views point into `data`; returns nullopt when the
// chunk is truncated or its packageSize disagrees with the chunk size.
inline std::optional<DecodedFrame> DecodeFrame(const void* data, size_t size) noexcept
{
    if (data == nullptr || size < sizeof(uint32_t) + 2) {
        return std::nullopt;
    }
    const auto* begin = static_cast<const uint8_t*>(data);
    uint32_t packageSize = 0;
    std::memcpy(&packageSize, begin, sizeof(packageSize));
    if (packageSize > size || packageSize < sizeof(uint32_t) + 2) {
        return std::nullopt;
    }

    const uint8_t* cur = begin + sizeof(packageSize);
    const uint8_t* end = begin + packageSize;
    auto take = [&end, &cur](size_t n) -> const uint8_t* {
        if (static_cast<size_t>(end - cur) < n) {
            return nullptr;
        }
        const uint8_t* p = cur;
        cur += n;
        return p;
    };

    DecodedFrame frame;
    const uint8_t* len8 = take(1);
    if (len8 == nullptr) {
        return std::nullopt;
    }
    const uint8_t* ser = take(*len8);
    if (ser == nullptr) {
        return std::nullopt;
    }
    frame.serializationType = std::string_view(reinterpret_cast<const char*>(ser), *len8);

    const uint8_t* num = take(1);
    if (num == nullptr) {
        return std::nullopt;
    }
    for (size_t ii = 0; ii < *num; ++ii) {
        std::string_view parts[2];
        for (auto& part : parts) {
            if (!ReadContextField(take, part)) {
                return std::nullopt;
            }
        }
        frame.ctxMeta.emplace_back(parts[0], parts[1]);
    }
    frame.payload = cur;
    frame.payloadSize = static_cast<size_t>(end - cur);
    return frame;
}

} // namespace ibmw::extensions::dma_broker_extension::internal
