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

#include "dma_broker/internal/mepoo/mem_pool.h"

#include <atomic>
#include <cstddef>

namespace dma_broker {

void MemPool::Configure(uint8_t* segmentBase, PayloadPoolState* state, ChunkManagement* managementBase) noexcept
{
    segmentBase_ = segmentBase;
    state_ = state;
    managementBase_ = managementBase;
    freeList_.Configure(state, managementBase);
}

bool MemPool::IsConfigured() const noexcept
{
    return segmentBase_ != nullptr && state_ != nullptr && managementBase_ != nullptr;
}

void MemPool::InitializeFreeList() noexcept
{
    freeList_.Initialize();
}

PayloadPoolState* MemPool::State() noexcept
{
    return state_;
}

const PayloadPoolState* MemPool::State() const noexcept
{
    return state_;
}

ChunkHeader* MemPool::GetChunk() noexcept
{
    return GetChunkImpl(nullptr);
}

ChunkHeader* MemPool::GetChunk(const LoanContext& context) noexcept
{
    return GetChunkImpl(&context);
}

ChunkHeader* MemPool::GetChunkImpl(const LoanContext* context) noexcept
{
    if (!IsConfigured()) {
        return nullptr;
    }

    uint32_t chunkId = INVALID_CHUNK_ID;
    if (!freeList_.Pop(chunkId)) {
        state_->chunksDroppedLoanFail.fetch_add(1U, std::memory_order_relaxed);
        return nullptr;
    }

    auto* hdr = HeaderAt(chunkId);
    auto* management = ManagementAt(chunkId);
    if (!hdr || !management) {
        state_->chunksDroppedLoanFail.fetch_add(1U, std::memory_order_relaxed);
        return nullptr;
    }

    management->refCount.store(0U, std::memory_order_relaxed);
    management->publishHoldActive.store(0U, std::memory_order_relaxed);
    management->loanOwnerRuntimeId.store(context ? context->runtimeId : INVALID_RUNTIME_ID, std::memory_order_relaxed);
    management->loanOwnerKind.store(
        context ? static_cast<uint32_t>(context->ownerKind) : static_cast<uint32_t>(LoanOwnerKind::NONE),
        std::memory_order_relaxed);
    management->loanOwnerEndpointId.store(context ? context->endpointId : UINT32_MAX, std::memory_order_relaxed);
    management->loanOwnerEndpointSlot.store(context ? context->endpointSlot : UINT32_MAX, std::memory_order_relaxed);
    hdr->poolId = state_->poolId;
    hdr->chunkId = chunkId;
    hdr->topicId = context ? context->topicId : 0U;
    hdr->payloadSize = 0U;
    hdr->sequence = 0U;
    hdr->timestampNs = 0U;
    hdr->fanoutBeginNs = 0U;
    hdr->fanoutEndNs = 0U;
    IncrementUsedAtomic(*state_);
    management->state.store(static_cast<uint32_t>(ChunkState::LOAN_RESERVED), std::memory_order_release);
    management->state.store(static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT), std::memory_order_release);
    return hdr;
}

bool MemPool::FreeChunk(ChunkHeader& chunk, ChunkManagement& management) noexcept
{
    if (!IsConfigured() || management.poolId != state_->poolId || management.chunkId >= state_->chunkCount) {
        return false;
    }
    const uint32_t freeState = static_cast<uint32_t>(ChunkState::FREE);
    uint32_t stateBeforeFree = management.state.load(std::memory_order_acquire);
    bool transitionedToFree = false;
    while (stateBeforeFree != freeState) {
        uint32_t expected = stateBeforeFree;
        if (management.state.compare_exchange_weak(expected, freeState, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
            transitionedToFree = true;
            break;
        }
        stateBeforeFree = expected;
    }

    if (!transitionedToFree) {
        return true;
    }

    management.refCount.store(0U, std::memory_order_relaxed);
    management.publishHoldActive.store(0U, std::memory_order_relaxed);
    management.loanOwnerRuntimeId.store(INVALID_RUNTIME_ID, std::memory_order_relaxed);
    management.loanOwnerKind.store(static_cast<uint32_t>(LoanOwnerKind::NONE), std::memory_order_relaxed);
    management.loanOwnerEndpointId.store(UINT32_MAX, std::memory_order_relaxed);
    management.loanOwnerEndpointSlot.store(UINT32_MAX, std::memory_order_relaxed);
    chunk.payloadSize = 0U;
    chunk.sequence = 0U;
    chunk.timestampNs = 0U;
    chunk.fanoutBeginNs = 0U;
    chunk.fanoutEndNs = 0U;
    if (!freeList_.Push(management.chunkId)) {
        management.state.store(stateBeforeFree, std::memory_order_release);
        return false;
    }
    DecrementUsedAtomic(*state_);
    return true;
}

bool MemPool::ReclaimLoanedChunk(ChunkHeader& chunk, ChunkManagement& management, uint32_t runtimeId) noexcept
{
    if (!IsConfigured() || management.poolId != state_->poolId || management.chunkId >= state_->chunkCount ||
        runtimeId == INVALID_RUNTIME_ID) {
        return false;
    }

    uint32_t stateValue = management.state.load(std::memory_order_acquire);
    const bool reclaimableState = stateValue == static_cast<uint32_t>(ChunkState::LOAN_RESERVED) ||
                                  stateValue == static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT) ||
                                  stateValue == static_cast<uint32_t>(ChunkState::PUBLISHING);
    if (!reclaimableState || management.loanOwnerRuntimeId.load(std::memory_order_acquire) != runtimeId) {
        return false;
    }

    const uint32_t claimedState = stateValue;
    if (!management.state.compare_exchange_strong(stateValue, static_cast<uint32_t>(ChunkState::FREE),
                                                  std::memory_order_acq_rel, std::memory_order_acquire)) {
        return false;
    }

    management.refCount.store(0U, std::memory_order_relaxed);
    management.publishHoldActive.store(0U, std::memory_order_relaxed);
    management.loanOwnerRuntimeId.store(INVALID_RUNTIME_ID, std::memory_order_relaxed);
    management.loanOwnerKind.store(static_cast<uint32_t>(LoanOwnerKind::NONE), std::memory_order_relaxed);
    management.loanOwnerEndpointId.store(UINT32_MAX, std::memory_order_relaxed);
    management.loanOwnerEndpointSlot.store(UINT32_MAX, std::memory_order_relaxed);
    chunk.payloadSize = 0U;
    chunk.sequence = 0U;
    chunk.timestampNs = 0U;
    chunk.fanoutBeginNs = 0U;
    chunk.fanoutEndNs = 0U;
    if (!freeList_.Push(management.chunkId)) {
        management.state.store(claimedState, std::memory_order_release);
        return false;
    }
    DecrementUsedAtomic(*state_);
    return true;
}

bool MemPool::RetainRef(ChunkManagement& management) noexcept
{
    if (!IsConfigured() || management.poolId != state_->poolId || management.chunkId >= state_->chunkCount) {
        return false;
    }

    if (management.state.load(std::memory_order_acquire) != static_cast<uint32_t>(ChunkState::QUEUED)) {
        return false;
    }

    uint32_t refCount = management.refCount.load(std::memory_order_acquire);
    while (refCount != 0U && refCount != UINT32_MAX) {
        if (management.refCount.compare_exchange_weak(refCount, refCount + 1U, std::memory_order_acq_rel,
                                                      std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

bool MemPool::ReleasePublishHold(ChunkManagement& management, bool countReclaimed, bool& wasFreed) noexcept
{
    wasFreed = false;
    if (!IsConfigured() || management.poolId != state_->poolId || management.chunkId >= state_->chunkCount) {
        return false;
    }

    uint32_t expected = 1U;
    if (!management.publishHoldActive.compare_exchange_strong(expected, 0U, std::memory_order_acq_rel,
                                                              std::memory_order_acquire)) {
        return false;
    }

    return ReleaseRef(ChunkRef{}, management, countReclaimed, wasFreed);
}

bool MemPool::ReleaseRef(const ChunkRef&, ChunkManagement& management, bool countReclaimed, bool& wasFreed) noexcept
{
    wasFreed = false;
    if (!IsConfigured() || management.poolId != state_->poolId || management.chunkId >= state_->chunkCount) {
        return false;
    }

    auto* hdr = HeaderAt(management.chunkId);
    if (!hdr) {
        return false;
    }

    uint32_t refCount = management.refCount.load(std::memory_order_acquire);
    while (refCount != 0U) {
        const uint32_t nextRefCount = refCount - 1U;
        if (!management.refCount.compare_exchange_weak(refCount, nextRefCount, std::memory_order_acq_rel,
                                                       std::memory_order_acquire)) {
            continue;
        }

        if (countReclaimed) {
            state_->chunksReclaimed.fetch_add(1U, std::memory_order_relaxed);
        }
        if (nextRefCount == 0U) {
            FreeChunk(*hdr, management);
            wasFreed = true;
        }
        return true;
    }
    return false;
}

ChunkHeader* MemPool::HeaderAt(uint32_t chunkId) noexcept
{
    if (!IsConfigured() || chunkId >= state_->chunkCount) {
        return nullptr;
    }
    auto* base = segmentBase_ + state_->regionOffset;
    return reinterpret_cast<ChunkHeader*>(base + static_cast<size_t>(chunkId) * state_->chunkSize);
}

const ChunkHeader* MemPool::HeaderAt(uint32_t chunkId) const noexcept
{
    if (!IsConfigured() || chunkId >= state_->chunkCount) {
        return nullptr;
    }
    const auto* base = segmentBase_ + state_->regionOffset;
    return reinterpret_cast<const ChunkHeader*>(base + static_cast<size_t>(chunkId) * state_->chunkSize);
}

ChunkManagement* MemPool::ManagementAt(uint32_t chunkId) noexcept
{
    if (!IsConfigured() || chunkId >= state_->chunkCount) {
        return nullptr;
    }
    return &managementBase_[chunkId];
}

const ChunkManagement* MemPool::ManagementAt(uint32_t chunkId) const noexcept
{
    if (!IsConfigured() || chunkId >= state_->chunkCount) {
        return nullptr;
    }
    return &managementBase_[chunkId];
}

void MemPool::IncrementUsedAtomic(PayloadPoolState& state) noexcept
{
    const uint32_t used = state.usedChunks.fetch_add(1U, std::memory_order_relaxed) + 1U;
    const uint32_t free = (used > state.chunkCount) ? 0U : (state.chunkCount - used);
    uint32_t prev = state.minFree.load(std::memory_order_relaxed);
    while (free < prev && !state.minFree.compare_exchange_weak(prev, free, std::memory_order_relaxed)) {
        // CAS retry on contention
    }
    state.chunksLoaned.fetch_add(1U, std::memory_order_relaxed);
}

void MemPool::DecrementUsedAtomic(PayloadPoolState& state) noexcept
{
    state.usedChunks.fetch_sub(1U, std::memory_order_relaxed);
}

} // namespace dma_broker
