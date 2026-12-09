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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_USED_CHUNK_LIST_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_USED_CHUNK_LIST_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/chunk_ref.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

// Single-consumer held-chunk registry inspired by iceoryx UsedChunkList.
// Runtime operations use the index lists; crash cleanup ignores those lists
// and scans the independently published 64-bit tokens.
class UsedChunkList {
public:
    UsedChunkList() noexcept { Reset(1U); }

    UsedChunkList(const UsedChunkList&) = delete;
    UsedChunkList& operator=(const UsedChunkList&) = delete;

    void Reset(uint32_t maxHeld) noexcept
    {
        capacity_ = maxHeld < MAX_HELD_PER_SUBSCRIBER ? maxHeld : MAX_HELD_PER_SUBSCRIBER;
        usedHead_ = INVALID_INDEX;
        freeHead_ = capacity_ == 0U ? INVALID_INDEX : 0U;
        heldCount_ = 0U;
        for (uint32_t i = 0U; i < MAX_HELD_PER_SUBSCRIBER; ++i) {
            next_[i] = (i + 1U < capacity_) ? i + 1U : INVALID_INDEX;
            tokens_[i].store(EMPTY_TOKEN, std::memory_order_relaxed);
        }
        synchronizer_.clear(std::memory_order_release);
    }

    bool Insert(const ChunkRef& ref, uint32_t generation) noexcept
    {
        if (ref.managementId == INVALID_CHUNK_MANAGEMENT_ID || freeHead_ == INVALID_INDEX) {
            return false;
        }

        const uint32_t index = freeHead_;
        const uint32_t nextFree = next_[index];
        tokens_[index].store(MakeToken(ref.managementId, generation), std::memory_order_release);
        next_[index] = usedHead_;
        usedHead_ = index;
        freeHead_ = nextFree;
        ++heldCount_;
        synchronizer_.clear(std::memory_order_release);
        return true;
    }

    bool Remove(const ChunkRef& ref, uint32_t generation) noexcept
    {
        if (ref.managementId == INVALID_CHUNK_MANAGEMENT_ID) {
            return false;
        }

        uint32_t previous = INVALID_INDEX;
        for (uint32_t current = usedHead_; current != INVALID_INDEX; current = next_[current]) {
            const uint64_t token = tokens_[current].load(std::memory_order_acquire);
            if (ManagementId(token) != ref.managementId || TokenGeneration(token) != generation) {
                previous = current;
                continue;
            }

            if (previous == INVALID_INDEX) {
                usedHead_ = next_[current];
            } else {
                next_[previous] = next_[current];
            }
            next_[current] = freeHead_;
            freeHead_ = current;
            tokens_[current].store(EMPTY_TOKEN, std::memory_order_release);
            --heldCount_;
            synchronizer_.clear(std::memory_order_release);
            return true;
        }
        return false;
    }

    bool Full() const noexcept { return freeHead_ == INVALID_INDEX; }

    uint32_t Size() const noexcept { return heldCount_; }

    template <typename ReclaimHandler>
    void ReclaimAll(ReclaimHandler&& reclaimHandler) noexcept
    {
        synchronizer_.test_and_set(std::memory_order_acquire);
        for (auto& tokenStorage : tokens_) {
            const uint64_t token = tokenStorage.exchange(EMPTY_TOKEN, std::memory_order_acq_rel);
            if (token != EMPTY_TOKEN) {
                reclaimHandler(ManagementId(token));
            }
        }
        Reset(capacity_);
    }

private:
    static constexpr uint32_t INVALID_INDEX = MAX_HELD_PER_SUBSCRIBER;
    static constexpr uint64_t EMPTY_TOKEN = 0U;

    static uint64_t MakeToken(uint32_t managementId, uint32_t generation) noexcept
    {
        return (static_cast<uint64_t>(generation) << 32U) | (static_cast<uint64_t>(managementId) + 1U);
    }

    static uint32_t ManagementId(uint64_t token) noexcept
    {
        return token == EMPTY_TOKEN ? INVALID_CHUNK_MANAGEMENT_ID : static_cast<uint32_t>((token & UINT32_MAX) - 1U);
    }

    static uint32_t TokenGeneration(uint64_t token) noexcept { return static_cast<uint32_t>(token >> 32U); }

    std::atomic_flag synchronizer_ = ATOMIC_FLAG_INIT;
    uint32_t usedHead_;
    uint32_t freeHead_;
    uint32_t capacity_;
    uint32_t heldCount_;
    uint32_t next_[MAX_HELD_PER_SUBSCRIBER];
    std::atomic<uint64_t> tokens_[MAX_HELD_PER_SUBSCRIBER];
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_USED_CHUNK_LIST_HPP
