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

#ifndef DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_RECEIVER_HPP
#define DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_RECEIVER_HPP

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

struct RpcReceiverContext {
    RpcReceiverData* receiver{nullptr};
    std::atomic<uint32_t>* lifecycle{nullptr};
    std::atomic<uint32_t>* endpointId{nullptr};
    std::atomic<uint32_t>* generation{nullptr};
    uint32_t expectedId{UINT32_MAX};
    RpcMessageKind expectedMessageKind{RpcMessageKind::REQUEST};
    WaitSetAttachmentKind waitsetKind{WaitSetAttachmentKind::NONE};
};

class RpcChunkReceiver {
public:
    explicit RpcChunkReceiver(MemoryManager& memory) noexcept;

    RpcTakeResult TryGet(const RpcReceiverContext& context) noexcept;
    bool Release(const RpcReceiverContext& context, const ChunkRef& ref) noexcept;
    bool HasData(const RpcReceiverContext& context) noexcept;
    uint32_t Reclaim(RpcReceiverData& receiver) noexcept;

private:
    MemoryManager& memory_;
    WaitSetNotifier waitsetNotifier_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_RPC_CHUNK_RECEIVER_HPP
