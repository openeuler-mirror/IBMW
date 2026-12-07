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

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "test_helpers.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

class MemoryManagerTest : public ::testing::Test {
public:
    void SetUp() override { shmName = test::UniqueShmName("dma_broker_mepoo"); }

    void TearDown() override { test::CleanupShm(shmName); }

    std::string shmName;
    BrokerConfig cfg{test::MakeBrokerConfig()};
};

TEST_F(MemoryManagerTest, CreateLaysOutPoolsAndCanOpenExistingMapping)
{
    MemoryManager creator{shmName, cfg};
    ASSERT_TRUE(creator.IsValid()) << creator.Error();
    ASSERT_NE(creator.State(), nullptr);

    EXPECT_EQ(creator.State()->magic, SHARED_STATE_MAGIC);
    EXPECT_EQ(creator.State()->version, SHARED_STATE_VERSION);
    EXPECT_EQ(creator.State()->mepoo.nPools, 2U);
    EXPECT_EQ(creator.State()->mepoo.payloadPoolStates[0].poolId, 0U);
    EXPECT_EQ(creator.State()->mepoo.payloadPoolStates[0].payloadCapacity, 64U);
    EXPECT_EQ(creator.State()->mepoo.payloadPoolStates[1].poolId, 1U);
    EXPECT_EQ(creator.State()->mepoo.payloadPoolStates[1].payloadCapacity, 128U);
    EXPECT_EQ(creator.State()->mepoo.payloadPoolStates[0].sharingMethod, PayloadMemorySharingMethod::POSIX_SHM);
    EXPECT_EQ(creator.State()->totalShmSize, ((sizeof(SharedState) + 63U) & ~size_t{63U}));
    EXPECT_GT(creator.State()->mepoo.payloadPoolStates[1].regionOffset,
              creator.State()->mepoo.payloadPoolStates[0].regionOffset);

    MemoryManager opener{shmName};
    ASSERT_TRUE(opener.IsValid()) << opener.Error();
    ASSERT_NE(opener.State(), nullptr);
    EXPECT_EQ(opener.State()->totalShmSize, creator.State()->totalShmSize);
    EXPECT_EQ(opener.State()->mepoo.nPools, creator.State()->mepoo.nPools);
    EXPECT_EQ(opener.GetMemPool(1)->State()->payloadCapacity, 128U);
}

TEST_F(MemoryManagerTest, LoanAndFreeRecycleTheSameChunk)
{
    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    auto loan0 = memory.GetChunk(0U);
    ASSERT_EQ(loan0.error, PublisherLoanError::OK);
    ASSERT_NE(loan0.chunk, nullptr);
    EXPECT_EQ(loan0.chunk->poolId, 0U);
    EXPECT_EQ(loan0.chunk->chunkId, 0U);
    ASSERT_TRUE(loan0.payload.CanCpuAccessDirectly());
    ASSERT_NE(loan0.payload.payloadAddress, nullptr);
    EXPECT_EQ(loan0.payload.capacityBytes, 64U);
    EXPECT_NE(loan0.payload.payloadAddress, loan0.chunk);
    EXPECT_EQ(memory.GetMemPool(0U)->State()->usedChunks.load(std::memory_order_relaxed), 1U);

    ChunkRef ref0{INVALID_CHUNK_MANAGEMENT_ID, loan0.chunk->poolId, loan0.chunk->chunkId, 16U, 7U};
    EXPECT_EQ(memory.Payload(ref0), loan0.payload.payloadAddress);
    EXPECT_TRUE(memory.FreeChunk(*loan0.chunk));
    EXPECT_EQ(memory.GetMemPool(0U)->State()->usedChunks.load(std::memory_order_relaxed), 0U);

    auto loan1 = memory.GetChunk(0U);
    ASSERT_EQ(loan1.error, PublisherLoanError::OK);
    ASSERT_NE(loan1.chunk, nullptr);
    EXPECT_EQ(loan1.chunk->chunkId, 0U);
}

TEST_F(MemoryManagerTest, ReleaseRefCountsDownAndEventuallyFreesChunk)
{
    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    auto loan = memory.GetChunk(0U);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);

    auto* management = memory.GetMemPool(0U)->ManagementAt(loan.chunk->chunkId);
    ASSERT_NE(management, nullptr);
    management->refCount.store(2U, std::memory_order_relaxed);

    ChunkRef ref{INVALID_CHUNK_MANAGEMENT_ID, loan.chunk->poolId, loan.chunk->chunkId, 0U, 0U};
    EXPECT_TRUE(memory.ReleaseRef(ref));
    EXPECT_EQ(management->refCount.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(memory.GetMemPool(0U)->State()->usedChunks.load(std::memory_order_relaxed), 1U);

    EXPECT_TRUE(memory.ReleaseRef(ref));
    EXPECT_EQ(management->refCount.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(memory.GetMemPool(0U)->State()->usedChunks.load(std::memory_order_relaxed), 0U);

    auto loanAgain = memory.GetChunk(0U);
    ASSERT_EQ(loanAgain.error, PublisherLoanError::OK);
    ASSERT_NE(loanAgain.chunk, nullptr);
    EXPECT_EQ(loanAgain.chunk->chunkId, 0U);
}

TEST_F(MemoryManagerTest, ResolvesOnlyExactPayloadAddressesAcrossPools)
{
    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    for (uint32_t poolId = 0U; poolId < 2U; ++poolId) {
        auto loan = memory.GetChunk(poolId);
        ASSERT_EQ(loan.error, PublisherLoanError::OK);
        ASSERT_NE(loan.chunk, nullptr);
        loan.chunk->payloadSize = 16U + poolId;
        loan.chunk->sequence = 100U + poolId;

        ChunkRef resolved{};
        ASSERT_TRUE(loan.payload.CanCpuAccessDirectly());
        auto* payload = static_cast<uint8_t*>(loan.payload.payloadAddress);
        ASSERT_TRUE(memory.ResolveChunkRef(payload, resolved));
        EXPECT_EQ(resolved.poolId, poolId);
        EXPECT_EQ(resolved.chunkId, loan.chunk->chunkId);
        EXPECT_EQ(resolved.managementId,
                  memory.GetMemPool(poolId)->State()->managementStartIndex + loan.chunk->chunkId);
        EXPECT_EQ(resolved.payloadSize, loan.chunk->payloadSize);
        EXPECT_EQ(resolved.sequence, loan.chunk->sequence);

        ChunkRef invalid{};
        EXPECT_FALSE(memory.ResolveChunkRef(loan.chunk, invalid));
        EXPECT_FALSE(memory.ResolveChunkRef(payload + 1U, invalid));
        EXPECT_TRUE(memory.FreeChunk(*loan.chunk));
    }

    ChunkRef invalid{};
    uint8_t externalByte = 0U;
    EXPECT_FALSE(memory.ResolveChunkRef(nullptr, invalid));
    EXPECT_FALSE(memory.ResolveChunkRef(&externalByte, invalid));
}

TEST_F(MemoryManagerTest, CpuPayloadIsSharedButMappedOutsideTheControlSegment)
{
    MemoryManager creator{shmName, cfg};
    ASSERT_TRUE(creator.IsValid()) << creator.Error();
    MemoryManager opener{shmName};
    ASSERT_TRUE(opener.IsValid()) << opener.Error();

    auto loan = creator.GetChunk(1U);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);
    ASSERT_TRUE(loan.payload.CanCpuAccessDirectly());

    const auto controlBegin = reinterpret_cast<uintptr_t>(creator.State());
    const auto controlEnd = controlBegin + creator.State()->totalShmSize;
    const auto creatorPayload = reinterpret_cast<uintptr_t>(loan.payload.payloadAddress);
    EXPECT_TRUE(creatorPayload < controlBegin || creatorPayload >= controlEnd);

    constexpr char value[] = "separate-payload-shm";
    std::memcpy(loan.payload.payloadAddress, value, sizeof(value));
    loan.chunk->payloadSize = sizeof(value);
    ChunkRef ref{INVALID_CHUNK_MANAGEMENT_ID, loan.chunk->poolId, loan.chunk->chunkId, loan.chunk->payloadSize, 0U};
    const auto* openedPayload = opener.Payload(ref);
    ASSERT_NE(openedPayload, nullptr);
    EXPECT_NE(openedPayload, loan.payload.payloadAddress);
    EXPECT_EQ(std::memcmp(openedPayload, value, sizeof(value)), 0);

    EXPECT_TRUE(creator.FreeChunk(*loan.chunk));
}

TEST_F(MemoryManagerTest, RuntimeOwnedMappingsAreReusedAcrossMemoryManagers)
{
    MemoryManager creator{shmName, cfg};
    ASSERT_TRUE(creator.IsValid()) << creator.Error();

    auto mappings = std::make_shared<PayloadPoolMappingManager>();
    MemoryManager first{shmName, mappings};
    MemoryManager second{shmName, mappings};
    ASSERT_TRUE(first.IsValid()) << first.Error();
    ASSERT_TRUE(second.IsValid()) << second.Error();
    EXPECT_EQ(first.GetPayloadPoolMappingManager().get(), second.GetPayloadPoolMappingManager().get());
    EXPECT_EQ(mappings->GetPoolMapping(0U), first.GetPayloadPoolMappingManager()->GetPoolMapping(0U));

    auto loan = creator.GetChunk(0U);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);
    ChunkRef ref{INVALID_CHUNK_MANAGEMENT_ID, loan.chunk->poolId, loan.chunk->chunkId, 0U, 0U};
    EXPECT_EQ(first.Payload(ref), second.Payload(ref));
    EXPECT_TRUE(creator.FreeChunk(*loan.chunk));
}

TEST_F(MemoryManagerTest, OutOfChunksAndRecycleBehaveLikeARealPool)
{
    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    std::vector<ChunkHeader*> loans;
    for (uint32_t i = 0U; i < 4U; ++i) {
        auto loan = memory.GetChunk(1U);
        ASSERT_EQ(loan.error, PublisherLoanError::OK);
        ASSERT_NE(loan.chunk, nullptr);
        loans.push_back(loan.chunk);
    }

    auto exhausted = memory.GetChunk(1U);
    EXPECT_EQ(exhausted.error, PublisherLoanError::OUT_OF_CHUNKS);
    EXPECT_EQ(exhausted.chunk, nullptr);

    EXPECT_TRUE(memory.FreeChunk(*loans[1]));

    auto recycled = memory.GetChunk(1U);
    ASSERT_EQ(recycled.error, PublisherLoanError::OK);
    ASSERT_NE(recycled.chunk, nullptr);
    EXPECT_EQ(recycled.chunk->chunkId, loans[1]->chunkId);
}

} // namespace
