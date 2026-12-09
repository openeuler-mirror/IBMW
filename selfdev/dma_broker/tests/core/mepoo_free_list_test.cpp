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
#include "test_helpers.h"

#include <array>
#include <atomic>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

class FreeListTest : public ::testing::Test {
public:
    void SetUp() override
    {
        meta.chunkCount = static_cast<uint32_t>(management.size());
        meta.freeHeadAba.store(FreeList::PackHead(0U, FreeList::END_OF_LIST), std::memory_order_relaxed);
        for (auto& entry : management) {
            entry.state.store(static_cast<uint32_t>(ChunkState::FREE), std::memory_order_relaxed);
            entry.nextFreeChunkId = FreeList::ACQUIRED_CHUNK_ID;
        }
        freeList.Configure(&meta, management.data());
    }

    PayloadPoolState meta{};
    std::array<ChunkManagement, 4U> management{};
    FreeList freeList{};
};

TEST_F(FreeListTest, InitializeChainsAllChunksInOrder)
{
    freeList.Initialize();

    const uint64_t head = meta.freeHeadAba.load(std::memory_order_relaxed);
    EXPECT_EQ(FreeList::HeadChunkId(head), 0U);
    EXPECT_EQ(FreeList::HeadAbaCounter(head), 0U);
    EXPECT_EQ(management[0].nextFreeChunkId, 1U);
    EXPECT_EQ(management[1].nextFreeChunkId, 2U);
    EXPECT_EQ(management[2].nextFreeChunkId, 3U);
    EXPECT_EQ(management[3].nextFreeChunkId, FreeList::END_OF_LIST);
}

TEST_F(FreeListTest, PopReturnsChunkIdsInOrderUntilExhausted)
{
    freeList.Initialize();

    uint32_t chunkId = INVALID_CHUNK_ID;
    for (uint32_t expected = 0U; expected < management.size(); ++expected) {
        EXPECT_TRUE(freeList.Pop(chunkId));
        EXPECT_EQ(chunkId, expected);
    }

    EXPECT_FALSE(freeList.Pop(chunkId));
}

TEST_F(FreeListTest, PushRecyclesFreedChunkToHead)
{
    freeList.Initialize();

    uint32_t chunkId = INVALID_CHUNK_ID;
    ASSERT_TRUE(freeList.Pop(chunkId));
    EXPECT_EQ(chunkId, 0U);
    EXPECT_EQ(management[0].nextFreeChunkId, FreeList::ACQUIRED_CHUNK_ID);

    EXPECT_TRUE(freeList.Push(chunkId));

    EXPECT_TRUE(freeList.Pop(chunkId));
    EXPECT_EQ(chunkId, 0U);
}

TEST_F(FreeListTest, PushRejectsDoubleFreeStyleReplay)
{
    freeList.Initialize();

    uint32_t chunkId = INVALID_CHUNK_ID;
    ASSERT_TRUE(freeList.Pop(chunkId));

    EXPECT_TRUE(freeList.Push(chunkId));

    EXPECT_FALSE(freeList.Push(chunkId));
}

TEST_F(FreeListTest, AbaCounterAdvancesOnPopAndPush)
{
    freeList.Initialize();
    EXPECT_EQ(FreeList::HeadAbaCounter(meta.freeHeadAba.load(std::memory_order_relaxed)), 0U);

    uint32_t chunkId = INVALID_CHUNK_ID;
    ASSERT_TRUE(freeList.Pop(chunkId));
    EXPECT_EQ(FreeList::HeadAbaCounter(meta.freeHeadAba.load(std::memory_order_relaxed)), 1U);

    ASSERT_TRUE(freeList.Push(chunkId));
    EXPECT_EQ(FreeList::HeadAbaCounter(meta.freeHeadAba.load(std::memory_order_relaxed)), 2U);
}

} // namespace
