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

#ifndef DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_SENDER_HPP
#define DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_SENDER_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/ports/rpc_receiver_data.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/rpc_header.h"
#include "dma_broker/internal/popo/waitset/wait_set_data.h"
#include "dma_broker/internal/popo/waitset/wait_set_notifier.h"
#include "dma_broker/popo/rpc_types.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

struct RpcSenderContext {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    LoanOwnerKind ownerKind{LoanOwnerKind::NONE};
    uint32_t endpointId{UINT32_MAX};
    uint32_t endpointSlot{UINT32_MAX};
    uint32_t serviceId{INVALID_SERVICE_ID};
};

struct RpcReceiverTarget {
    RpcReceiverData* receiver{nullptr};
    std::atomic<uint32_t>* lifecycle{nullptr};
    std::atomic<uint32_t>* endpointId{nullptr};
    std::atomic<uint32_t>* generation{nullptr};
    uint32_t expectedId{UINT32_MAX};
    uint32_t expectedGeneration{0U};
    WaitSetAttachmentKind waitsetKind{WaitSetAttachmentKind::NONE};
};

class RpcChunkSender {
public:
    explicit RpcChunkSender(MemoryManager& memory) noexcept;

    RpcSendError Send(const RpcSenderContext& sender, const RpcReceiverTarget& target, const RpcHeader& rpcHeader,
                      const void* payload, uint32_t payloadSize) noexcept;
    uint32_t ReclaimOrphanLoans(uint32_t runtimeId, LoanOwnerKind ownerKind) noexcept;

private:
    static void WriteRpcChunkPayload(ChunkHeader& chunk, uint8_t* rawPayload, uint32_t serviceId,
                                     const RpcHeader& rpcHeader, const void* payload, uint32_t payloadSize,
                                     uint32_t totalSize) noexcept;
    RpcSendError EnqueueRpcChunk(const RpcReceiverTarget& target, ChunkManagement& management, uint32_t size,
                                 uint64_t sequence) noexcept;

    MemoryManager& memory_;
    WaitSetNotifier waitsetNotifier_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_SENDER_HPP
