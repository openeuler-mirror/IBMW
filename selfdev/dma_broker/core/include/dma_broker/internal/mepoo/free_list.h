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

#ifndef DMA_BROKER_INTERNAL_MEPOO_FREE_LIST_HPP
#define DMA_BROKER_INTERNAL_MEPOO_FREE_LIST_HPP

#include "dma_broker/internal/mepoo/chunk_management.h"
#include "dma_broker/mepoo/payload_pool_state.h"

#include <cstdint>

namespace dma_broker {

// Lock-free, index-based free-list for one MemPool. This mirrors the iceoryx
// LoFFLi shape: an atomic head combines the next free index with an ABA counter,
// while the next-index array lives in ChunkManagement inside our shm segment.
class FreeList {
public:
    static constexpr uint32_t END_OF_LIST = INVALID_CHUNK_ID;
    static constexpr uint32_t ACQUIRED_CHUNK_ID = INVALID_CHUNK_ID - 1U;

    FreeList() noexcept = default;

    void Configure(PayloadPoolState* state, ChunkManagement* managementBase) noexcept;
    bool IsConfigured() const noexcept;

    void Initialize() noexcept;
    bool Pop(uint32_t& chunkId) noexcept;
    bool Push(uint32_t chunkId) noexcept;

    static uint64_t PackHead(uint32_t abaCounter, uint32_t chunkId) noexcept;
    static uint32_t HeadAbaCounter(uint64_t packedHead) noexcept;
    static uint32_t HeadChunkId(uint64_t packedHead) noexcept;

private:
    bool IsValidListIndex(uint32_t chunkId) const noexcept;

    PayloadPoolState* state_{nullptr};
    ChunkManagement* managementBase_{nullptr};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_FREE_LIST_HPP
