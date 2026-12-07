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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_RPC_RECEIVER_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_RPC_RECEIVER_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/popo/ports/subscriber_chunk_queue.h"
#include "dma_broker/internal/popo/ports/used_chunk_list.h"
#include "dma_broker/internal/popo/waitset/wait_set_binding.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

struct RpcReceiverData {
    SubscriberChunkQueue chunkQueue{};
    UsedChunkList usedChunks{};
    std::atomic<uint64_t> waitsetBinding{NO_WAITSET_BINDING};
    std::atomic<uint32_t> producerOperations{0U};
    std::atomic<uint32_t> receiverOperations{0U};
    std::atomic<uint32_t> queuedCount{0U};
    std::atomic<uint32_t> userHeld{0U};
    uint32_t queueCapacity{RPC_QUEUE_CAPACITY};
    uint32_t maxHeld{1U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_RPC_RECEIVER_DATA_HPP
