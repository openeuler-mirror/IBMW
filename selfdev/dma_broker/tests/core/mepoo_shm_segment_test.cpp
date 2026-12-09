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

#include "dma_broker/internal/mepoo/shm_segment.h"
#include "test_helpers.h"

#include <new>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

class ShmSegmentTest : public ::testing::Test {
public:
    void SetUp() override
    {
        shmName = test::UniqueShmName("dma_broker_shm_segment");
        test::CleanupShm(shmName);
    }

    void TearDown() override { test::CleanupShm(shmName); }

    std::string shmName;
};

TEST_F(ShmSegmentTest, CreateMapsRequestedSizeAndCloseUnmapsIt)
{
    constexpr size_t requestedSize = sizeof(SharedState) + 4096U;

    ShmSegment segment;
    ASSERT_TRUE(segment.Create(shmName, requestedSize)) << segment.Error();

    EXPECT_TRUE(segment.IsValid());
    EXPECT_NE(segment.State(), nullptr);
    EXPECT_EQ(segment.MappedSize(), requestedSize);

    new (segment.State()) SharedState{};
    segment.State()->magic = SHARED_STATE_MAGIC;
    EXPECT_EQ(segment.State()->magic, SHARED_STATE_MAGIC);

    segment.Close();
    EXPECT_FALSE(segment.IsValid());
    EXPECT_EQ(segment.State(), nullptr);
    EXPECT_EQ(segment.MappedSize(), 0U);
}

TEST_F(ShmSegmentTest, OpenExistingSegmentSeesTheSameSharedState)
{
    constexpr size_t requestedSize = sizeof(SharedState) + 8192U;

    ShmSegment creator;
    ASSERT_TRUE(creator.Create(shmName, requestedSize)) << creator.Error();
    new (creator.State()) SharedState{};
    creator.State()->magic = SHARED_STATE_MAGIC;
    creator.State()->version = SHARED_STATE_VERSION;
    creator.State()->totalShmSize = requestedSize;

    ShmSegment opener;
    ASSERT_TRUE(opener.Open(shmName)) << opener.Error();

    EXPECT_TRUE(opener.IsValid());
    EXPECT_EQ(opener.MappedSize(), requestedSize);
    EXPECT_EQ(opener.State()->magic, SHARED_STATE_MAGIC);
    EXPECT_EQ(opener.State()->version, SHARED_STATE_VERSION);
    EXPECT_EQ(opener.State()->totalShmSize, requestedSize);

    opener.State()->version = SHARED_STATE_VERSION + 1U;
    EXPECT_EQ(creator.State()->version, SHARED_STATE_VERSION + 1U);
}

TEST_F(ShmSegmentTest, OpenMissingSegmentFailsAndLeavesObjectInvalid)
{
    ShmSegment segment;

    EXPECT_FALSE(segment.Open(shmName));
    EXPECT_FALSE(segment.IsValid());
    EXPECT_EQ(segment.State(), nullptr);
    EXPECT_EQ(segment.MappedSize(), 0U);
    EXPECT_FALSE(segment.Error().empty());
}

TEST_F(ShmSegmentTest, CreateWithZeroSizeFailsAndCanBeRetried)
{
    ShmSegment segment;

    EXPECT_FALSE(segment.Create(shmName, 0U));
    EXPECT_FALSE(segment.IsValid());
    EXPECT_EQ(segment.State(), nullptr);
    EXPECT_FALSE(segment.Error().empty());

    constexpr size_t requestedSize = sizeof(SharedState);
    ASSERT_TRUE(segment.Create(shmName, requestedSize)) << segment.Error();
    EXPECT_TRUE(segment.IsValid());
    EXPECT_EQ(segment.MappedSize(), requestedSize);
}

} // namespace
