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

#include "dma_broker/internal/mepoo/free_list.h"

#include <atomic>

namespace dma_broker {

void FreeList::Configure(PayloadPoolState* state, ChunkManagement* managementBase) noexcept
{
    state_ = state;
    managementBase_ = managementBase;
}

bool FreeList::IsConfigured() const noexcept
{
    return state_ != nullptr && managementBase_ != nullptr;
}

void FreeList::Initialize() noexcept
{
    if (!IsConfigured()) {
        return;
    }

    for (uint32_t c = 0U; c < state_->chunkCount; ++c) {
        managementBase_[c].nextFreeChunkId = (c + 1U < state_->chunkCount) ? (c + 1U) : END_OF_LIST;
    }
    const uint32_t initialHead = (state_->chunkCount > 0U) ? 0U : END_OF_LIST;
    state_->freeHeadAba.store(PackHead(0U, initialHead), std::memory_order_release);
}

bool FreeList::Pop(uint32_t& chunkId) noexcept
{
    if (!IsConfigured()) {
        return false;
    }

    uint64_t oldHead = state_->freeHeadAba.load(std::memory_order_acquire);
    while (true) {
        const uint32_t currentHeadChunkId = HeadChunkId(oldHead);
        if (currentHeadChunkId == END_OF_LIST) {
            return false;
        }
        if (!IsValidListIndex(currentHeadChunkId)) {
            return false;
        }

        const uint32_t nextChunkId = managementBase_[currentHeadChunkId].nextFreeChunkId;
        if (nextChunkId != END_OF_LIST && !IsValidListIndex(nextChunkId)) {
            return false;
        }

        const uint32_t nextAbaCounter = HeadAbaCounter(oldHead) + 1U;
        const uint64_t newHead = PackHead(nextAbaCounter, nextChunkId);
        if (state_->freeHeadAba.compare_exchange_weak(oldHead, newHead, std::memory_order_acq_rel,
                                                      std::memory_order_acquire)) {
            managementBase_[currentHeadChunkId].nextFreeChunkId = ACQUIRED_CHUNK_ID;
            chunkId = currentHeadChunkId;
            return true;
        }
    }
}

bool FreeList::Push(uint32_t chunkId) noexcept
{
    if (!IsConfigured() || !IsValidListIndex(chunkId)) {
        return false;
    }

    auto& management = managementBase_[chunkId];
    if (management.nextFreeChunkId != ACQUIRED_CHUNK_ID) {
        return false;
    }

    uint64_t oldHead = state_->freeHeadAba.load(std::memory_order_acquire);
    while (true) {
        const uint32_t oldHeadChunkId = HeadChunkId(oldHead);
        if (oldHeadChunkId != END_OF_LIST && !IsValidListIndex(oldHeadChunkId)) {
            return false;
        }

        management.nextFreeChunkId = oldHeadChunkId;
        const uint32_t nextAbaCounter = HeadAbaCounter(oldHead) + 1U;
        const uint64_t newHead = PackHead(nextAbaCounter, chunkId);
        if (state_->freeHeadAba.compare_exchange_weak(oldHead, newHead, std::memory_order_acq_rel,
                                                      std::memory_order_acquire)) {
            return true;
        }
    }
}

uint64_t FreeList::PackHead(uint32_t abaCounter, uint32_t chunkId) noexcept
{
    return (static_cast<uint64_t>(abaCounter) << 32U) | static_cast<uint64_t>(chunkId);
}

uint32_t FreeList::HeadAbaCounter(uint64_t packedHead) noexcept
{
    return static_cast<uint32_t>(packedHead >> 32U);
}

uint32_t FreeList::HeadChunkId(uint64_t packedHead) noexcept
{
    return static_cast<uint32_t>(packedHead & 0xFFFFFFFFULL);
}

bool FreeList::IsValidListIndex(uint32_t chunkId) const noexcept
{
    return chunkId < state_->chunkCount;
}

} // namespace dma_broker
