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

#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"

#include "dma_broker/internal/sync/process_shared_mutex.h"

#include <atomic>

namespace dma_broker {
namespace {
bool AddLoanedChunkLocked(PublisherPortData& publisher, uint32_t managementId) noexcept
{
    if (managementId == INVALID_CHUNK_MANAGEMENT_ID || publisher.loanedCount >= MAX_LOANED_CHUNKS_PER_PUBLISHER) {
        return false;
    }
    for (uint32_t i = 0U; i < publisher.loanedCount; ++i) {
        if (publisher.loanedManagementIds[i] == managementId) {
            return false;
        }
    }
    publisher.loanedManagementIds[publisher.loanedCount++] = managementId;
    return true;
}

bool RemoveLoanedChunkLocked(PublisherPortData& publisher, uint32_t managementId) noexcept
{
    if (managementId == INVALID_CHUNK_MANAGEMENT_ID) {
        return false;
    }
    for (uint32_t i = 0U; i < publisher.loanedCount; ++i) {
        if (publisher.loanedManagementIds[i] != managementId) {
            continue;
        }
        const uint32_t last = publisher.loanedCount - 1U;
        publisher.loanedManagementIds[i] = publisher.loanedManagementIds[last];
        publisher.loanedManagementIds[last] = INVALID_CHUNK_MANAGEMENT_ID;
        --publisher.loanedCount;
        return true;
    }
    return false;
}

bool ReclaimPublisherOwnedChunk(MemPool& pool, ChunkHeader& header, ChunkManagement& management, uint32_t runtimeId,
                                uint32_t& freedChunks) noexcept
{
    const uint32_t stateValue = management.state.load(std::memory_order_acquire);
    if ((stateValue == static_cast<uint32_t>(ChunkState::PUBLISHING) ||
         stateValue == static_cast<uint32_t>(ChunkState::QUEUED)) &&
        management.publishHoldActive.load(std::memory_order_acquire) == 1U) {
        bool wasFreed = false;
        if (pool.ReleasePublishHold(management, true, wasFreed) && wasFreed) {
            ++freedChunks;
        }
        if (!wasFreed) {
            management.loanOwnerRuntimeId.store(INVALID_RUNTIME_ID, std::memory_order_relaxed);
            management.loanOwnerKind.store(static_cast<uint32_t>(LoanOwnerKind::NONE), std::memory_order_relaxed);
            management.loanOwnerEndpointId.store(UINT32_MAX, std::memory_order_relaxed);
            management.loanOwnerEndpointSlot.store(UINT32_MAX, std::memory_order_relaxed);
        }
        return true;
    }

    if (pool.ReclaimLoanedChunk(header, management, runtimeId)) {
        pool.State()->chunksReclaimed.fetch_add(1U, std::memory_order_relaxed);
        ++freedChunks;
        return true;
    }
    return false;
}

bool HasLoanedChunkLocked(const PublisherPortData& publisher, uint32_t managementId) noexcept
{
    if (managementId == INVALID_CHUNK_MANAGEMENT_ID) {
        return false;
    }
    for (uint32_t i = 0U; i < publisher.loanedCount; ++i) {
        if (publisher.loanedManagementIds[i] == managementId) {
            return true;
        }
    }
    return false;
}

void SnapshotFanoutTargetsLocked(SharedState& state, const PublisherPortData& publisher,
                                 FanoutTargetSnapshot& snapshot) noexcept
{
    snapshot = FanoutTargetSnapshot{};
    for (uint32_t i = 0U; i < publisher.subscriberCount && snapshot.count < MAX_SUBSCRIBERS_PER_PUBLISHER; ++i) {
        const uint32_t slot = publisher.subscriberSlots[i];
        const uint32_t subscriberId = publisher.subscriberIds[i];
        const uint32_t subscriberGeneration = publisher.subscriberGenerations[i];
        if (slot == INVALID_SUBSCRIBER_SLOT || slot >= MAX_SUBSCRIBERS || subscriberId == 0U ||
            subscriberGeneration == 0U) {
            continue;
        }
        snapshot.ports[snapshot.count] = &state.popo.subscriberPorts[slot];
        snapshot.slots[snapshot.count] = slot;
        snapshot.subscriberIds[snapshot.count] = subscriberId;
        snapshot.subscriberGenerations[snapshot.count] = subscriberGeneration;
        ++snapshot.count;
    }
}

PublisherPortData* LockActivePublisher(PublisherPortData& publisher, uint32_t publisherId) noexcept
{
    if (publisherId == INVALID_PUBLISHER_ID) {
        return nullptr;
    }

    LockProcessSharedMutex(publisher.mutex);
    if (!publisher.active || publisher.publisherId != publisherId) {
        UnlockProcessSharedMutex(publisher.mutex);
        return nullptr;
    }
    return &publisher;
}

void UnlockPublisher(PublisherPortData* publisher) noexcept
{
    if (publisher) {
        UnlockProcessSharedMutex(publisher->mutex);
    }
}

} // namespace

ChunkSender::ChunkSender(MemoryManager& memory) noexcept : memory_(memory), distributor_(memory) {}

PublisherLoanResult ChunkSender::LoanChunk(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t topicId,
                                           uint32_t runtimeId, uint32_t publisherId,
                                           const ChunkSettings& settings) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }
    if (publisherSlot >= MAX_PUBLISHERS || runtimeId == INVALID_RUNTIME_ID || publisherId == INVALID_PUBLISHER_ID) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }

    LockProcessSharedMutex(publisher.mutex);
    if (!publisher.active || publisher.publisherId != publisherId || publisher.ownerRuntimeId != runtimeId ||
        publisher.topicId != topicId) {
        UnlockProcessSharedMutex(publisher.mutex);
        return PublisherLoanResult{PublisherLoanError::TOPIC_NOT_FOUND, nullptr};
    }

    LoanContext context{};
    context.runtimeId = runtimeId;
    context.ownerKind = LoanOwnerKind::PUBLISHER;
    context.endpointId = publisherId;
    context.endpointSlot = publisherSlot;
    context.topicId = topicId;
    auto result = memory_.GetChunkForSender(settings, publisher.allocationKind, publisher.specializedPoolId, context);
    if (result.error == PublisherLoanError::OK && result.chunk) {
        auto* management = memory_.ManagementFor(*result.chunk);
        const bool tracked = management && AddLoanedChunkLocked(publisher, management->managementId);
        if (!tracked) {
            memory_.FreeChunk(*result.chunk);
            result = PublisherLoanResult{PublisherLoanError::OUT_OF_CHUNKS, nullptr};
        }
    }
    UnlockProcessSharedMutex(publisher.mutex);
    return result;
}

bool ChunkSender::CancelLoan(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t publisherId,
                             ChunkHeader& chunk) noexcept
{
    auto* management = memory_.ManagementFor(chunk);
    if (!management) {
        return false;
    }
    if (publisherId == INVALID_PUBLISHER_ID || publisherSlot == INVALID_PUBLISHER_SLOT ||
        publisherSlot >= MAX_PUBLISHERS || management->managementId == INVALID_CHUNK_MANAGEMENT_ID) {
        return false;
    }

    auto* lockedPublisher = LockActivePublisher(publisher, publisherId);
    if (!lockedPublisher) {
        return false;
    }
    const bool removed =
        management->state.load(std::memory_order_acquire) == static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT) &&
        RemoveLoanedChunkLocked(*lockedPublisher, management->managementId);
    UnlockPublisher(lockedPublisher);
    if (!removed) {
        return false;
    }
    return memory_.FreeChunk(chunk);
}

ChunkRef ChunkSender::PrepareChunkForFanout(ChunkHeader& chunk, ChunkManagement& management, uint32_t payloadSize,
                                            uint64_t sequence, uint64_t publishNs, uint64_t fanoutBeginNs) noexcept
{
    // After subscriber queues are notified, the chunk may be taken/released and
    // recycled immediately. Keep all shared ChunkHeader writes before fanout.
    chunk.payloadSize = payloadSize;
    chunk.sequence = sequence;
    chunk.timestampNs = publishNs;
    chunk.fanoutBeginNs = fanoutBeginNs;
    chunk.fanoutEndNs = MemoryManager::NowNs();
    management.refCount.store(1U, std::memory_order_release);
    management.publishHoldActive.store(1U, std::memory_order_release);
    management.state.store(static_cast<uint32_t>(ChunkState::QUEUED), std::memory_order_release);
    return ChunkRef{management.managementId, management.poolId, management.chunkId, payloadSize, sequence};
}

bool ChunkSender::PublishChunk(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t publisherId,
                               ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept
{
    auto* state = memory_.State();
    auto* management = memory_.ManagementFor(chunk);
    if (!state || !management || management->poolId >= state->mepoo.nPools) {
        return false;
    }

    auto& meta = state->mepoo.payloadPoolStates[management->poolId];
    if (payloadSize > meta.payloadCapacity) {
        return false;
    }

    const uint64_t publishNs = MemoryManager::NowNs();

    if (publisherId == INVALID_PUBLISHER_ID || publisherSlot == INVALID_PUBLISHER_SLOT ||
        publisherSlot >= MAX_PUBLISHERS) {
        return false;
    }

    const uint64_t fanoutBeginNs = MemoryManager::NowNs();
    FanoutTargetSnapshot targets{};
    auto* lockedPublisher = LockActivePublisher(publisher, publisherId);
    if (!lockedPublisher) {
        return false;
    }
    if (!HasLoanedChunkLocked(*lockedPublisher, management->managementId)) {
        UnlockPublisher(lockedPublisher);
        return false;
    }
    uint32_t expectedState = static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT);
    if (!management->state.compare_exchange_strong(expectedState, static_cast<uint32_t>(ChunkState::PUBLISHING),
                                                   std::memory_order_acq_rel, std::memory_order_acquire)) {
        UnlockPublisher(lockedPublisher);
        return false;
    }
    SnapshotFanoutTargetsLocked(*state, *lockedPublisher, targets);

    if (targets.count == 0U) {
        const bool removed = RemoveLoanedChunkLocked(*lockedPublisher, management->managementId);
        UnlockPublisher(lockedPublisher);
        const bool freed = memory_.FreeChunk(chunk);
        return removed && freed;
    }

    const auto ref = PrepareChunkForFanout(chunk, *management, payloadSize, sequence, publishNs, fanoutBeginNs);

    uint32_t rejectedTargets = 0U;
    distributor_.DeliverToSnapshotTargets(targets, ref, meta, rejectedTargets);

    const bool removed = RemoveLoanedChunkLocked(*lockedPublisher, management->managementId);
    bool wasFreed = false;
    const bool released = memory_.ReleasePublishHoldLocked(ref, false, wasFreed);
    UnlockPublisher(lockedPublisher);
    return removed && released;
}

uint32_t ChunkSender::ReclaimPublisherLoansLocked(PublisherPortData& publisher, uint32_t runtimeId) noexcept
{
    uint32_t freedChunks = 0U;
    for (uint32_t i = 0U; i < publisher.loanedCount; ++i) {
        const uint32_t managementId = publisher.loanedManagementIds[i];
        auto* management = memory_.GetChunkManagement(managementId);
        auto* pool = management ? memory_.GetMemPool(management->poolId) : nullptr;
        auto* header = management && pool ? pool->HeaderAt(management->chunkId) : nullptr;
        if (!management || !pool || !header) {
            continue;
        }
        ReclaimPublisherOwnedChunk(*pool, *header, *management, runtimeId, freedChunks);
    }
    ClearPublisherLoansLocked(publisher);
    return freedChunks;
}

uint32_t ChunkSender::ReclaimOrphanPublisherLoans(uint32_t runtimeId) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID) {
        return 0U;
    }

    uint32_t freedChunks = 0U;
    for (uint32_t poolId = 0U; poolId < state->mepoo.nPools; ++poolId) {
        auto* pool = memory_.GetMemPool(poolId);
        auto* meta = pool ? pool->State() : nullptr;
        if (!pool || !meta) {
            continue;
        }
        for (uint32_t chunkId = 0U; chunkId < meta->chunkCount; ++chunkId) {
            auto* management = pool->ManagementAt(chunkId);
            auto* header = pool->HeaderAt(chunkId);
            if (!management || !header || management->loanOwnerRuntimeId.load(std::memory_order_acquire) != runtimeId ||
                management->loanOwnerKind.load(std::memory_order_acquire) !=
                    static_cast<uint32_t>(LoanOwnerKind::PUBLISHER)) {
                continue;
            }
            ReclaimPublisherOwnedChunk(*pool, *header, *management, runtimeId, freedChunks);
        }
    }
    return freedChunks;
}

void ChunkSender::ClearPublisherLoansLocked(PublisherPortData& publisher) noexcept
{
    publisher.loanedCount = 0U;
    for (auto& managementId : publisher.loanedManagementIds) {
        managementId = INVALID_CHUNK_MANAGEMENT_ID;
    }
}

} // namespace dma_broker
