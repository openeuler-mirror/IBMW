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

#ifndef DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_RECEIVER_HPP
#define DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_RECEIVER_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/building_blocks/subscriber_take_result.h"
#include "dma_broker/internal/popo/waitset/wait_set_notifier.h"

#include <cstdint>

namespace dma_broker {

struct SubscriberPortData;

// Subscriber data-path helper. The caller resolves SubscriberPortData during
// registration/control-plane work and passes the concrete port on the hot path.
class ChunkReceiver {
public:
    explicit ChunkReceiver(MemoryManager& memory) noexcept;

    SubscriberTakeResult TryGet(SubscriberPortData& port, uint32_t subscriberId) noexcept;
    bool Release(SubscriberPortData& port, uint32_t subscriberId, const ChunkRef& ref) noexcept;
    // This internal overload remains CPU-only. External-memory release must go
    // through Subscriber so its payload-storage synchronization hook is executed.
    bool Release(SubscriberPortData& port, uint32_t subscriberId, const void* payload) noexcept;
    bool HasData(SubscriberPortData& port, uint32_t subscriberId) noexcept;

    uint32_t ReclaimSubscriberChunks(SubscriberPortData& port) noexcept;

private:
    MemoryManager& memory_;
    WaitSetNotifier waitsetNotifier_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_RECEIVER_HPP
