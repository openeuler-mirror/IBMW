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

#ifndef DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_DISTRIBUTOR_HPP
#define DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_DISTRIBUTOR_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/building_blocks/fanout_target_snapshot.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/internal/popo/waitset/wait_set_notifier.h"
#include "dma_broker/mepoo/chunk_ref.h"
#include "dma_broker/mepoo/payload_pool_state.h"

#include <cstdint>

namespace dma_broker {

// Publisher-side fanout helper. It pushes ChunkRefs into pre-matched
// SubscriberPortData queues; subscriber user code later takes from those queues.
class ChunkDistributor {
public:
    explicit ChunkDistributor(MemoryManager& memory) noexcept;

    uint32_t DeliverToSnapshotTargets(const FanoutTargetSnapshot& targets, ChunkRef ref, PayloadPoolState& meta,
                                      uint32_t& rejectedTargets) noexcept;

private:
    bool PushToQueue(SubscriberPortData& queue, ChunkRef ref, PayloadPoolState& meta) noexcept;

    MemoryManager& memory_;
    WaitSetNotifier waitsetNotifier_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_DISTRIBUTOR_HPP
