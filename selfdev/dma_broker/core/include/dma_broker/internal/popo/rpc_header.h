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

#ifndef DMA_BROKER_INTERNAL_POPO_RPC_HEADER_HPP
#define DMA_BROKER_INTERNAL_POPO_RPC_HEADER_HPP

#include "dma_broker/constants.h"

#include <cstdint>
#include <type_traits>

namespace dma_broker {

enum class RpcMessageKind : uint16_t {
    REQUEST = 1U,
    RESPONSE = 2U,
};

constexpr uint16_t RPC_HEADER_VERSION = 1U;

struct alignas(8) RpcHeader {
    uint16_t version{RPC_HEADER_VERSION};
    uint16_t messageKind{0U};
    uint32_t clientId{INVALID_CLIENT_ID};
    uint32_t clientSlotHint{INVALID_CLIENT_SLOT};
    int64_t sequenceId{0};
    uint8_t clientGid[ENDPOINT_GID_LENGTH]{};
};

static_assert(std::is_trivially_copyable<RpcHeader>::value, "RpcHeader must be shared-memory safe");
static_assert(sizeof(RpcHeader) % 8U == 0U, "ROS payload following RpcHeader must stay 8-byte aligned");

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_RPC_HEADER_HPP
