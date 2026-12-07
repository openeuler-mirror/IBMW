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

#include <array>
#include <atomic>
#include <cstdint>
#include <new>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

class MemPoolTest : public ::testing::Test {
public:
    static constexpr uint32_t POOL_ID = 3U;
    static constexpr uint32_t CHUNK_COUNT = 3U;
    static constexpr uint32_t PAYLOAD_CAPACITY = 32U;
    static constexpr uint32_t STRIDE = 128U;
    static constexpr uint32_t MANAGEMENT_START_INDEX = 17U;

    void SetUp() override
    {
        meta.poolId = POOL_ID;
        meta.chunkSize = STRIDE;
        meta.chunkCount = CHUNK_COUNT;
        meta.payloadCapacity = PAYLOAD_CAPACITY;
        meta.managementStartIndex = MANAGEMENT_START_INDEX;
        meta.regionOffset = 0U;
        meta.usedChunks.store(0U, std::memory_order_relaxed);
        meta.minFree.store(CHUNK_COUNT, std::memory_order_relaxed);
        meta.chunksLoaned.store(0U, std::memory_order_relaxed);
        meta.chunksDroppedLoanFail.store(0U, std::memory_order_relaxed);
        meta.chunksDroppedQueueFull.store(0U, std::memory_order_relaxed);
        meta.chunksReclaimed.store(0U, std::memory_order_relaxed);

        for (uint32_t c = 0U; c < CHUNK_COUNT; ++c) {
            auto* hdr = RawHeader(c);
            new (hdr) ChunkHeader{};
            hdr->poolId = POOL_ID;
            hdr->chunkId = c;
            hdr->payloadCapacity = PAYLOAD_CAPACITY;

            management[c].managementId = MANAGEMENT_START_INDEX + c;
            management[c].poolId = POOL_ID;
            management[c].chunkId = c;
            management[c].nextFreeChunkId = INVALID_CHUNK_ID;
            management[c].loanOwnerRuntimeId.store(INVALID_RUNTIME_ID, std::memory_order_relaxed);
            management[c].loanOwnerKind.store(static_cast<uint32_t>(LoanOwnerKind::NONE), std::memory_order_relaxed);
            management[c].loanOwnerEndpointId.store(UINT32_MAX, std::memory_order_relaxed);
            management[c].loanOwnerEndpointSlot.store(UINT32_MAX, std::memory_order_relaxed);
            management[c].state.store(static_cast<uint32_t>(ChunkState::FREE), std::memory_order_relaxed);
            management[c].refCount.store(0U, std::memory_order_relaxed);
        }

        pool.Configure(segment.data(), &meta, management.data());
        pool.InitializeFreeList();
    }

    ChunkHeader* RawHeader(uint32_t chunkId) noexcept
    {
        return reinterpret_cast<ChunkHeader*>(segment.data() + static_cast<size_t>(chunkId) * STRIDE);
    }

    alignas(64) std::array<uint8_t, STRIDE * CHUNK_COUNT> segment{};
    PayloadPoolState meta{};
    std::array<ChunkManagement, CHUNK_COUNT> management{};
    MemPool pool{};
};

TEST(MemPoolStandaloneTest, UnconfiguredPoolRejectsOperations)
{
    MemPool pool;
    bool wasFreed = true;
    ChunkManagement management;

    EXPECT_FALSE(pool.IsConfigured());
    EXPECT_EQ(pool.State(), nullptr);
    EXPECT_EQ(pool.GetChunk(), nullptr);
    EXPECT_EQ(pool.HeaderAt(0U), nullptr);
    EXPECT_EQ(pool.ManagementAt(0U), nullptr);
    ChunkRef ref{};
    EXPECT_FALSE(pool.ReleaseRef(ref, management, false, wasFreed));
    EXPECT_FALSE(wasFreed);
}

TEST_F(MemPoolTest, HeaderAndManagementResolveByChunkId)
{
    EXPECT_EQ(pool.HeaderAt(2U), RawHeader(2U));
    EXPECT_EQ(pool.ManagementAt(2U), &management[2U]);
    EXPECT_EQ(pool.HeaderAt(CHUNK_COUNT), nullptr);
    EXPECT_EQ(pool.ManagementAt(CHUNK_COUNT), nullptr);
}

TEST_F(MemPoolTest, GetChunkUpdatesHeaderManagementAndCounters)
{
    RawHeader(0U)->payloadSize = 99U;
    RawHeader(0U)->sequence = 88U;
    RawHeader(0U)->timestampNs = 77U;

    auto* chunk = pool.GetChunk();
    ASSERT_NE(chunk, nullptr);

    EXPECT_EQ(chunk, RawHeader(0U));
    EXPECT_EQ(chunk->poolId, POOL_ID);
    EXPECT_EQ(chunk->chunkId, 0U);
    EXPECT_EQ(chunk->payloadSize, 0U);
    EXPECT_EQ(chunk->sequence, 0U);
    EXPECT_EQ(chunk->timestampNs, 0U);
    EXPECT_EQ(chunk->topicId, 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));
    EXPECT_EQ(management[0U].loanOwnerRuntimeId.load(std::memory_order_relaxed), INVALID_RUNTIME_ID);
    EXPECT_EQ(management[0U].loanOwnerKind.load(std::memory_order_relaxed), static_cast<uint32_t>(LoanOwnerKind::NONE));
    EXPECT_EQ(management[0U].loanOwnerEndpointId.load(std::memory_order_relaxed), UINT32_MAX);
    EXPECT_EQ(management[0U].loanOwnerEndpointSlot.load(std::memory_order_relaxed), UINT32_MAX);
    EXPECT_EQ(management[0U].refCount.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].nextFreeChunkId, FreeList::ACQUIRED_CHUNK_ID);
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(meta.minFree.load(std::memory_order_relaxed), CHUNK_COUNT - 1U);
    EXPECT_EQ(meta.chunksLoaned.load(std::memory_order_relaxed), 1U);
}

TEST_F(MemPoolTest, GetChunkWithLoanContextWritesOwnerAndTopicMetadata)
{
    const LoanContext context{
        42U, LoanOwnerKind::PUBLISHER, 77U, 3U, 9U,
    };

    auto* chunk = pool.GetChunk(context);
    ASSERT_NE(chunk, nullptr);

    EXPECT_EQ(chunk, RawHeader(0U));
    EXPECT_EQ(chunk->topicId, context.topicId);
    EXPECT_EQ(management[0U].loanOwnerRuntimeId.load(std::memory_order_acquire), context.runtimeId);
    EXPECT_EQ(management[0U].loanOwnerKind.load(std::memory_order_acquire), static_cast<uint32_t>(context.ownerKind));
    EXPECT_EQ(management[0U].loanOwnerEndpointId.load(std::memory_order_acquire), context.endpointId);
    EXPECT_EQ(management[0U].loanOwnerEndpointSlot.load(std::memory_order_acquire), context.endpointSlot);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));
}

TEST_F(MemPoolTest, ReclaimLoanedChunkRejectsWrongOwnerAndQueuedState)
{
    const LoanContext context{
        42U, LoanOwnerKind::PUBLISHER, 77U, 3U, 9U,
    };

    auto* chunk = pool.GetChunk(context);
    ASSERT_NE(chunk, nullptr);

    EXPECT_FALSE(pool.ReclaimLoanedChunk(*chunk, management[0U], context.runtimeId + 1U));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));

    management[0U].state.store(static_cast<uint32_t>(ChunkState::QUEUED), std::memory_order_release);
    EXPECT_FALSE(pool.ReclaimLoanedChunk(*chunk, management[0U], context.runtimeId));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::QUEUED));
}

TEST_F(MemPoolTest, ReclaimLoanedChunkReturnsInFlightChunkToFreeList)
{
    const LoanContext context{
        42U, LoanOwnerKind::PUBLISHER, 77U, 3U, 9U,
    };

    auto* chunk = pool.GetChunk(context);
    ASSERT_NE(chunk, nullptr);
    chunk->payloadSize = 99U;
    chunk->sequence = 88U;
    chunk->timestampNs = 77U;

    EXPECT_TRUE(pool.ReclaimLoanedChunk(*chunk, management[0U], context.runtimeId));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(meta.chunksReclaimed.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
    EXPECT_EQ(management[0U].refCount.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].loanOwnerRuntimeId.load(std::memory_order_relaxed), INVALID_RUNTIME_ID);
    EXPECT_EQ(management[0U].loanOwnerKind.load(std::memory_order_relaxed), static_cast<uint32_t>(LoanOwnerKind::NONE));
    EXPECT_EQ(management[0U].loanOwnerEndpointId.load(std::memory_order_relaxed), UINT32_MAX);
    EXPECT_EQ(management[0U].loanOwnerEndpointSlot.load(std::memory_order_relaxed), UINT32_MAX);
    EXPECT_EQ(chunk->payloadSize, 0U);
    EXPECT_EQ(chunk->sequence, 0U);
    EXPECT_EQ(chunk->timestampNs, 0U);

    auto* recycled = pool.GetChunk();
    ASSERT_NE(recycled, nullptr);
    EXPECT_EQ(recycled->chunkId, 0U);
}

TEST_F(MemPoolTest, ReclaimLoanedChunkHandlesLoanReservedState)
{
    const LoanContext context{
        42U, LoanOwnerKind::PUBLISHER, 77U, 3U, 9U,
    };

    auto* chunk = pool.GetChunk(context);
    ASSERT_NE(chunk, nullptr);
    management[0U].state.store(static_cast<uint32_t>(ChunkState::LOAN_RESERVED), std::memory_order_release);

    EXPECT_TRUE(pool.ReclaimLoanedChunk(*chunk, management[0U], context.runtimeId));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
}

TEST_F(MemPoolTest, ReclaimLoanedChunkHandlesPublishingState)
{
    const LoanContext context{
        42U, LoanOwnerKind::PUBLISHER, 77U, 3U, 9U,
    };

    auto* chunk = pool.GetChunk(context);
    ASSERT_NE(chunk, nullptr);
    management[0U].state.store(static_cast<uint32_t>(ChunkState::PUBLISHING), std::memory_order_release);

    EXPECT_TRUE(pool.ReclaimLoanedChunk(*chunk, management[0U], context.runtimeId));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
}

TEST_F(MemPoolTest, OutOfChunksIncrementsLoanFailureCounter)
{
    for (uint32_t i = 0U; i < CHUNK_COUNT; ++i) {
        ASSERT_NE(pool.GetChunk(), nullptr);
    }

    EXPECT_EQ(pool.GetChunk(), nullptr);
    EXPECT_EQ(meta.chunksDroppedLoanFail.load(std::memory_order_relaxed), 1U);
}

TEST_F(MemPoolTest, FreeChunkRejectsForeignManagementAndKeepsCounters)
{
    auto* chunk = pool.GetChunk();
    ASSERT_NE(chunk, nullptr);

    ChunkManagement foreignManagement;
    foreignManagement.poolId = POOL_ID + 1U;
    foreignManagement.chunkId = chunk->chunkId;
    foreignManagement.state.store(static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT), std::memory_order_relaxed);

    EXPECT_FALSE(pool.FreeChunk(*chunk, foreignManagement));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));

    EXPECT_TRUE(pool.FreeChunk(*chunk, management[0U]));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::FREE));
}

TEST_F(MemPoolTest, FreeChunkIsIdempotentWhenChunkIsAlreadyFree)
{
    auto* chunk = pool.HeaderAt(0U);
    ASSERT_NE(chunk, nullptr);

    EXPECT_TRUE(pool.FreeChunk(*chunk, management[0U]));
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(FreeList::HeadChunkId(meta.freeHeadAba.load(std::memory_order_relaxed)), 0U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::FREE));
}

TEST_F(MemPoolTest, ReleaseRefRejectsZeroRefCount)
{
    auto* chunk = pool.GetChunk();
    ASSERT_NE(chunk, nullptr);
    management[0U].state.store(static_cast<uint32_t>(ChunkState::QUEUED), std::memory_order_relaxed);
    management[0U].refCount.store(0U, std::memory_order_relaxed);

    ChunkRef ref{MANAGEMENT_START_INDEX, POOL_ID, 0U, 0U, 0U};
    bool wasFreed = true;
    EXPECT_FALSE(pool.ReleaseRef(ref, management[0U], false, wasFreed));
    EXPECT_FALSE(wasFreed);
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::QUEUED));
}

TEST_F(MemPoolTest, ReleaseRefCountsDownReclaimsAndReturnsChunkToFreeList)
{
    auto* chunk = pool.GetChunk();
    ASSERT_NE(chunk, nullptr);
    management[0U].state.store(static_cast<uint32_t>(ChunkState::QUEUED), std::memory_order_relaxed);
    management[0U].refCount.store(2U, std::memory_order_relaxed);

    ChunkRef ref{MANAGEMENT_START_INDEX, POOL_ID, 0U, 0U, 0U};
    bool wasFreed = false;

    EXPECT_TRUE(pool.ReleaseRef(ref, management[0U], true, wasFreed));
    EXPECT_FALSE(wasFreed);
    EXPECT_EQ(management[0U].refCount.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(meta.chunksReclaimed.load(std::memory_order_relaxed), 1U);

    EXPECT_TRUE(pool.ReleaseRef(ref, management[0U], false, wasFreed));
    EXPECT_TRUE(wasFreed);
    EXPECT_EQ(management[0U].refCount.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(meta.usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(meta.chunksReclaimed.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management[0U].state.load(std::memory_order_relaxed), static_cast<uint32_t>(ChunkState::FREE));

    auto* recycled = pool.GetChunk();
    ASSERT_NE(recycled, nullptr);
    EXPECT_EQ(recycled->chunkId, 0U);
}

} // namespace
