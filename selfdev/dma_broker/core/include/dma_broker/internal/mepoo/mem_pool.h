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

#ifndef DMA_BROKER_INTERNAL_MEPOO_MEM_POOL_HPP
#define DMA_BROKER_INTERNAL_MEPOO_MEM_POOL_HPP

#include "dma_broker/internal/mepoo/chunk_management.h"
#include "dma_broker/internal/mepoo/free_list.h"
#include "dma_broker/mepoo/chunk_header.h"
#include "dma_broker/mepoo/chunk_ref.h"
#include "dma_broker/mepoo/payload_pool_state.h"

#include <cstdint>

namespace dma_broker {

struct LoanContext {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    LoanOwnerKind ownerKind{LoanOwnerKind::NONE};
    uint32_t endpointId{UINT32_MAX};
    uint32_t endpointSlot{UINT32_MAX};
    uint32_t topicId{0U};
};

// One fixed-size control-header pool. Payload address resolution belongs to
// the Runtime-owned PayloadPoolMappingManager collection.
class MemPool {
public:
    MemPool() noexcept = default;

    void Configure(uint8_t* segmentBase, PayloadPoolState* state, ChunkManagement* managementBase) noexcept;
    bool IsConfigured() const noexcept;
    void InitializeFreeList() noexcept;

    PayloadPoolState* State() noexcept;
    const PayloadPoolState* State() const noexcept;

    ChunkHeader* GetChunk() noexcept;
    ChunkHeader* GetChunk(const LoanContext& context) noexcept;
    bool FreeChunk(ChunkHeader& chunk, ChunkManagement& management) noexcept;
    bool ReclaimLoanedChunk(ChunkHeader& chunk, ChunkManagement& management, uint32_t runtimeId) noexcept;
    bool RetainRef(ChunkManagement& management) noexcept;
    bool ReleasePublishHold(ChunkManagement& management, bool countReclaimed, bool& wasFreed) noexcept;
    bool ReleaseRef(const ChunkRef& ref, ChunkManagement& management, bool countReclaimed, bool& wasFreed) noexcept;

    ChunkHeader* HeaderAt(uint32_t chunkId) noexcept;
    const ChunkHeader* HeaderAt(uint32_t chunkId) const noexcept;
    ChunkManagement* ManagementAt(uint32_t chunkId) noexcept;
    const ChunkManagement* ManagementAt(uint32_t chunkId) const noexcept;

private:
    ChunkHeader* GetChunkImpl(const LoanContext* context) noexcept;
    void IncrementUsedAtomic(PayloadPoolState& state) noexcept;
    void DecrementUsedAtomic(PayloadPoolState& state) noexcept;

    uint8_t* segmentBase_{nullptr};
    PayloadPoolState* state_{nullptr};
    ChunkManagement* managementBase_{nullptr};
    FreeList freeList_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_MEM_POOL_HPP
