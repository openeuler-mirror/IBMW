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

#include "engine/runtime_graph/runtime_protocol.h"

namespace ibmw::extensions::record_playback_extension {
using ibmw::runtime::core::runtime_graph::ConfigureRuntimeSocket;
using ibmw::runtime::core::runtime_graph::kRuntimeMaxControlMessage;
using ibmw::runtime::core::runtime_graph::kRuntimeMaxStreamHeader;
using ibmw::runtime::core::runtime_graph::kRuntimeMaxStreamPayload;
using ibmw::runtime::core::runtime_graph::kRuntimeProtocolVersion;
using ibmw::runtime::core::runtime_graph::kRuntimeSocketTimeout;
using ibmw::runtime::core::runtime_graph::kRuntimeTapMagic;
using ibmw::runtime::core::runtime_graph::RequireSameUid;
using ibmw::runtime::core::runtime_graph::RuntimeStreamHeader;

inline constexpr uint32_t kRuntimePlaybackMagic = 0x4942504c;
inline constexpr uint32_t kRuntimePlaybackTerminalMagic = 0x49425054;

struct RuntimeTerminalHeader {
    uint32_t magic;
    uint32_t protocol_version;
    uint32_t json_size;
    uint32_t reserved;
};
static_assert(sizeof(RuntimeTerminalHeader) == 16);
} // namespace ibmw::extensions::record_playback_extension
