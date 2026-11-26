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

#include <string_view>

#include "base/buffer_util.h"

namespace ibmw::extensions::zenoh_extension {

struct ZenohPayloadView {
    std::string_view serialization;
    std::string_view payload;
};

// Splits a received Zenoh message into its serialization format and payload.
// Throws BufferOutOfBoundsException on a truncated prefix or envelope and
// std::invalid_argument when the format is missing.
ZenohPayloadView DecodeZenohPayload(std::string_view bytes);

} // namespace ibmw::extensions::zenoh_extension
