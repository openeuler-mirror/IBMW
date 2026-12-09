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

#ifndef DMA_BROKER_POPO_RPC_TYPES_HPP
#define DMA_BROKER_POPO_RPC_TYPES_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/chunk_ref.h"
#include "dma_broker/popo/subscriber_take_result.h"

#include <array>
#include <cstdint>

namespace dma_broker {

enum class RpcSendError : uint8_t {
    OK = 0U,
    NOT_REGISTERED,
    NOT_CONNECTED,
    QUEUE_FULL,
    PAYLOAD_TOO_LARGE,
    OUT_OF_CHUNKS,
    STALE_TARGET,
    INTERNAL_ERROR,
};

struct RpcRequestId {
    std::array<uint8_t, ENDPOINT_GID_LENGTH> clientGid{};
    int64_t sequenceId{0};
};

struct RpcTakeResult {
    SubscriberTakeError error{SubscriberTakeError::TIMEOUT};
    ChunkRef ref{};
    RpcRequestId requestId{};
    const uint8_t* payload{nullptr};
    uint32_t payloadSize{0U};

    explicit operator bool() const noexcept { return error == SubscriberTakeError::OK && payload != nullptr; }
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_RPC_TYPES_HPP
