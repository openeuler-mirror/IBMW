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

#include "dma_broker/internal/popo/ports/used_chunk_list.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

TEST(PopoUsedChunkListTest, EnforcesConfiguredHeldLimitAndRejectsDuplicateRelease)
{
    UsedChunkList chunks;
    chunks.Reset(2U);
    const ChunkRef first{10U, 0U, 0U, 16U, 1U};
    const ChunkRef second{11U, 0U, 1U, 16U, 2U};
    const ChunkRef third{12U, 0U, 2U, 16U, 3U};

    EXPECT_TRUE(chunks.Insert(first, 7U));
    EXPECT_TRUE(chunks.Insert(second, 7U));
    EXPECT_TRUE(chunks.Full());
    EXPECT_FALSE(chunks.Insert(third, 7U));
    EXPECT_EQ(chunks.Size(), 2U);

    EXPECT_TRUE(chunks.Remove(first, 7U));
    EXPECT_FALSE(chunks.Remove(first, 7U));
    EXPECT_FALSE(chunks.Remove(second, 8U));
    EXPECT_TRUE(chunks.Remove(second, 7U));
    EXPECT_EQ(chunks.Size(), 0U);
}

TEST(PopoUsedChunkListTest, CrashCleanupScansPublishedTokens)
{
    UsedChunkList chunks;
    chunks.Reset(4U);
    ASSERT_TRUE(chunks.Insert(ChunkRef{21U, 0U, 0U, 16U, 1U}, 3U));
    ASSERT_TRUE(chunks.Insert(ChunkRef{22U, 0U, 1U, 16U, 2U}, 3U));

    std::vector<uint32_t> reclaimed;
    chunks.ReclaimAll([&reclaimed](uint32_t managementId) { reclaimed.push_back(managementId); });

    ASSERT_EQ(reclaimed.size(), 2U);
    EXPECT_NE(std::find(reclaimed.begin(), reclaimed.end(), 21U), reclaimed.end());
    EXPECT_NE(std::find(reclaimed.begin(), reclaimed.end(), 22U), reclaimed.end());
    EXPECT_EQ(chunks.Size(), 0U);
    EXPECT_FALSE(chunks.Full());
}

} // namespace
