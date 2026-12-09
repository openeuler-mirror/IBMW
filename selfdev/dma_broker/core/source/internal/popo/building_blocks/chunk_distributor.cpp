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

#include "dma_broker/internal/popo/building_blocks/chunk_distributor.h"

namespace dma_broker {

ChunkDistributor::ChunkDistributor(MemoryManager& memory) noexcept : memory_(memory), waitsetNotifier_(memory) {}

uint32_t ChunkDistributor::DeliverToSnapshotTargets(const FanoutTargetSnapshot& targets, ChunkRef ref,
                                                    PayloadPoolState& meta, uint32_t& rejectedTargets) noexcept
{
    rejectedTargets = 0U;

    uint32_t delivered = 0U;
    for (uint32_t i = 0U; i < targets.count; ++i) {
        auto* queue = targets.ports[i];
        const uint32_t slot = targets.slots[i];
        const uint32_t subscriberId = targets.subscriberIds[i];
        const uint32_t subscriberGeneration = targets.subscriberGenerations[i];
        if (!queue || slot == INVALID_SUBSCRIBER_SLOT || slot >= MAX_SUBSCRIBERS || subscriberId == 0U ||
            subscriberGeneration == 0U) {
            ++rejectedTargets;
            continue;
        }

        bool retained = false;
        bool pushed = false;
        if (IsSubscriberPortActive(queue->lifecycle) &&
            queue->subscriberId.load(std::memory_order_acquire) == subscriberId &&
            queue->generation.load(std::memory_order_acquire) == subscriberGeneration) {
            retained = memory_.RetainRefLocked(ref);
            pushed = retained && PushToQueue(*queue, ref, meta);
        }

        if (retained && !pushed) {
            memory_.ReleaseRef(ref);
        }
        if (pushed) {
            ++delivered;
        } else {
            ++rejectedTargets;
        }
    }
    return delivered;
}

bool ChunkDistributor::PushToQueue(SubscriberPortData& queue, ChunkRef ref, PayloadPoolState& meta) noexcept
{
    ref.queuePushNs = MemoryManager::NowNs();
    const auto prepared = waitsetNotifier_.PrepareNotification(queue);
    ref.waitsetNotifyNs = prepared.timestampNs;
    SubscriberChunkQueue::PushTicket ticket{};
    const bool pushed = queue.chunkQueue.Push(
        ref,
        [this, &meta](const ChunkRef& droppedRef) {
            meta.chunksDroppedQueueFull.fetch_add(1U, std::memory_order_relaxed);
            memory_.ReleaseRef(droppedRef);
        },
        ticket);
    if (!pushed) {
        return false;
    }
    waitsetNotifier_.PostPrepared(queue, prepared);
    return true;
}

} // namespace dma_broker
