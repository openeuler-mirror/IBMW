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

#include <cstddef>
#include <cstdint>
#include <optional>

#include "base/buffer_util.h"

namespace ibmw::extensions::iceoryx_extension::internal {

inline std::optional<uint32_t> ValidateEncodedPayloadSize(const void* payload, size_t payload_size) noexcept
{
    if (payload == nullptr || payload_size < sizeof(uint32_t)) {
        return std::nullopt;
    }

    const auto encoded_size = common::util::GetUint32FromBuf(static_cast<const char*>(payload));
    if (encoded_size < sizeof(uint32_t) || encoded_size > payload_size) {
        return std::nullopt;
    }

    return encoded_size;
}

} // namespace ibmw::extensions::iceoryx_extension::internal
