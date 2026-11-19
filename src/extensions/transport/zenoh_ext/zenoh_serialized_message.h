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

#include <stdexcept>
#include <string_view>

#include "base/buffer_util.h"

namespace ibmw::extensions::zenoh_extension {

struct ZenohPayloadView {
    std::string_view serialization;
    std::string_view payload;
};

inline ZenohPayloadView DecodeZenohPayload(std::string_view bytes)
{
    using namespace ibmw::common::util;
    // Throws BufferOutOfBoundsException on a truncated prefix or envelope.
    const auto envelope = GetLengthPrefixedPayload(bytes.data(), bytes.size());
    ConstBufferOperator body(envelope.data(), envelope.size());
    const auto format = body.GetString(BufferLenType::kUInt8);
    if (format.empty()) {
        throw std::invalid_argument("Missing Zenoh serialization format.");
    }
    const auto count = body.GetUint8();
    for (size_t index = 0; index < count; ++index) {
        static_cast<void>(body.GetString(BufferLenType::kUInt16));
        static_cast<void>(body.GetString(BufferLenType::kUInt16));
    }
    const auto payload = body.GetRemainingBuffer();
    return {.serialization = format, .payload = {payload.data(), payload.size()}};
}

} // namespace ibmw::extensions::zenoh_extension
