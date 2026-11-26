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

#include <gtest/gtest.h>

#include <cstdint>

#include "cpp/util/buffer.h"
#include "cpp/util/buffer_array_allocator.h"

namespace ibmw::util {

TEST(SimpleBufferArrayAllocatorTest, AllocateGrowsAndKeepsBuffers)
{
    ibmw_buffer_array_t array{nullptr, 0, 0};
    for (size_t ii = 0; ii < 9; ++ii) {
        auto buf = SimpleBufferArrayAllocator::Allocate(&array, ii + 1);
        ASSERT_NE(buf.data, nullptr);
        EXPECT_EQ(buf.len, ii + 1);
    }
    EXPECT_EQ(array.len, 9u);
    EXPECT_EQ(array.capacity, 16u);
    for (size_t ii = 0; ii < array.len; ++ii) {
        EXPECT_EQ(array.data[ii].len, ii + 1);
    }
    SimpleBufferArrayAllocator::Release(&array);
    EXPECT_EQ(array.data, nullptr);
    EXPECT_EQ(array.len, 0u);
    EXPECT_EQ(array.capacity, 0u);
}

TEST(SimpleBufferArrayAllocatorTest, ReserveNeverShrinks)
{
    ibmw_buffer_array_t array{nullptr, 0, 0};
    for (int ii = 0; ii < 3; ++ii) {
        SimpleBufferArrayAllocator::Allocate(&array, 8);
    }
    auto* data = array.data;
    EXPECT_TRUE(SimpleBufferArrayAllocator::Reserve(&array, 1));
    EXPECT_EQ(array.data, data);
    EXPECT_EQ(array.capacity, 4u);
    EXPECT_EQ(array.len, 3u);
    SimpleBufferArrayAllocator::Release(&array);
}

TEST(SimpleBufferArrayAllocatorTest, FailedReserveLeavesArrayUnchanged)
{
    ibmw_buffer_array_t array{nullptr, 0, 0};
    SimpleBufferArrayAllocator::Allocate(&array, 8);
    const ibmw_buffer_array_t before = array;
    EXPECT_FALSE(SimpleBufferArrayAllocator::NativeHandle()->reserve(nullptr, &array, SIZE_MAX));
    EXPECT_EQ(array.data, before.data);
    EXPECT_EQ(array.len, before.len);
    EXPECT_EQ(array.capacity, before.capacity);
    SimpleBufferArrayAllocator::Release(&array);
}

TEST(SimpleBufferArrayAllocatorTest, CapacityDoublingOverflowFailsCleanly)
{
    // Only the bookkeeping is faked: a full array whose doubled capacity would wrap.
    ibmw_buffer_t slot{nullptr, 0};
    ibmw_buffer_array_t array{&slot, SIZE_MAX / 2 + 1, SIZE_MAX / 2 + 1};
    auto buf = SimpleBufferArrayAllocator::Allocate(&array, 8);
    EXPECT_EQ(buf.data, nullptr);
    EXPECT_EQ(buf.len, 0u);
    EXPECT_EQ(array.data, &slot);
    EXPECT_EQ(array.len, SIZE_MAX / 2 + 1);
    EXPECT_EQ(array.capacity, SIZE_MAX / 2 + 1);
}

// API-005: buffers are carved contiguously; a size larger than what is left
// (including one that would wrap the pointer) fails without consuming bytes.
TEST(FlatBufferArrayAllocatorTest, OversizedAllocationFails)
{
    char region[16];
    FlatBufferArrayAllocator allocator(region, sizeof(region));
    ibmw_buffer_array_t array{nullptr, 0, 0};
    const auto* base = allocator.NativeHandle();
    auto first = base->allocate(base->ctx, &array, 10);
    auto second = base->allocate(base->ctx, &array, 6);
    EXPECT_EQ(first.data, region);
    EXPECT_EQ(second.data, region + 10);
    EXPECT_FALSE(allocator.IsOutOfMemory());

    FlatBufferArrayAllocator wrapping(region, sizeof(region));
    ibmw_buffer_array_t other{nullptr, 0, 0};
    const auto* wrapBase = wrapping.NativeHandle();
    wrapBase->allocate(wrapBase->ctx, &other, 10);
    auto huge = wrapBase->allocate(wrapBase->ctx, &other, SIZE_MAX - 5);
    EXPECT_EQ(huge.data, nullptr);
    EXPECT_TRUE(wrapping.IsOutOfMemory());
    EXPECT_EQ(other.len, 1u);

    FlatBufferArrayAllocator::Release(&array);
    FlatBufferArrayAllocator::Release(&other);
}

// API-003: reserve below the current length must not shrink the array.
TEST(FlatBufferArrayAllocatorTest, ReserveNeverShrinks)
{
    char region[64];
    FlatBufferArrayAllocator allocator(region, sizeof(region));
    ibmw_buffer_array_t array{nullptr, 0, 0};
    const auto* base = allocator.NativeHandle();
    for (int ii = 0; ii < 3; ++ii) {
        base->allocate(base->ctx, &array, 8);
    }
    auto* data = array.data;
    EXPECT_TRUE(base->reserve(base->ctx, &array, 1));
    EXPECT_EQ(array.data, data);
    EXPECT_EQ(array.capacity, 4u);
    EXPECT_FALSE(base->reserve(base->ctx, &array, SIZE_MAX));
    EXPECT_EQ(array.data, data);
    FlatBufferArrayAllocator::Release(&array);
}

namespace {

constexpr size_t REGION_SIZE = 64;
constexpr size_t SMALL_BUFFER = 8;
constexpr size_t GROWN_COUNT = 5;
constexpr size_t TINY_BUFFER = 4;
constexpr size_t HEAP_COUNT = 3;

// True when the descriptor array lives inside the allocator object, i.e. in its inline store.
bool UsesInlineStore(const InlineFlatBufferArrayAllocator& allocator, const ibmw_buffer_array_t& array)
{
    const auto* begin = reinterpret_cast<const char*>(&allocator);
    const auto* data = reinterpret_cast<const char*>(array.data);
    return data >= begin && data < begin + sizeof(allocator);
}

} // namespace

TEST(InlineFlatBufferArrayAllocatorTest, FirstBuffersUseInlineStore)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    auto first = base->allocate(base->ctx, &array, SMALL_BUFFER);
    EXPECT_TRUE(UsesInlineStore(allocator, array));
    EXPECT_EQ(array.capacity, InlineFlatBufferArrayAllocator::INLINE_CAPACITY);
    auto second = base->allocate(base->ctx, &array, SMALL_BUFFER);
    EXPECT_TRUE(UsesInlineStore(allocator, array));
    EXPECT_EQ(array.len, 2u);
    EXPECT_EQ(first.data, region);
    EXPECT_EQ(second.data, region + SMALL_BUFFER);
    EXPECT_EQ(array.data[1].data, region + SMALL_BUFFER);
    base->release(base->ctx, &array);
    EXPECT_EQ(array.data, nullptr);
    EXPECT_EQ(array.len, 0u);
    EXPECT_EQ(array.capacity, 0u);
}

TEST(InlineFlatBufferArrayAllocatorTest, GrowsToHeapAndKeepsBuffers)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    for (size_t ii = 0; ii < GROWN_COUNT; ++ii) {
        auto buf = base->allocate(base->ctx, &array, ii + 1);
        ASSERT_NE(buf.data, nullptr);
    }
    EXPECT_FALSE(UsesInlineStore(allocator, array));
    EXPECT_EQ(array.len, GROWN_COUNT);
    EXPECT_EQ(array.capacity, 8u);
    size_t offset = 0;
    for (size_t ii = 0; ii < array.len; ++ii) {
        EXPECT_EQ(array.data[ii].data, region + offset);
        EXPECT_EQ(array.data[ii].len, ii + 1);
        offset += ii + 1;
    }
    base->release(base->ctx, &array);
    EXPECT_EQ(array.data, nullptr);
    EXPECT_EQ(array.len, 0u);
    EXPECT_EQ(array.capacity, 0u);
}

TEST(InlineFlatBufferArrayAllocatorTest, ReserveNeverShrinksAndFailsCleanly)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    base->allocate(base->ctx, &array, SMALL_BUFFER);
    auto* inlineData = array.data;
    EXPECT_FALSE(base->reserve(base->ctx, &array, SIZE_MAX));
    EXPECT_EQ(array.data, inlineData);
    EXPECT_EQ(array.len, 1u);
    EXPECT_EQ(array.capacity, InlineFlatBufferArrayAllocator::INLINE_CAPACITY);

    for (int ii = 0; ii < 2; ++ii) {
        base->allocate(base->ctx, &array, SMALL_BUFFER);
    }
    auto* heapData = array.data;
    EXPECT_TRUE(base->reserve(base->ctx, &array, 1));
    EXPECT_EQ(array.data, heapData);
    EXPECT_EQ(array.capacity, 4u);
    EXPECT_FALSE(base->reserve(base->ctx, &array, SIZE_MAX));
    EXPECT_EQ(array.data, heapData);
    EXPECT_EQ(array.len, 3u);
    EXPECT_EQ(array.data[0].data, region);
    EXPECT_EQ(array.data[2].data, region + 2 * SMALL_BUFFER);
    base->release(base->ctx, &array);
}

TEST(InlineFlatBufferArrayAllocatorTest, ReserveChoosesInlineOrHeap)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t small{nullptr, 0, 0};
    EXPECT_TRUE(base->reserve(base->ctx, &small, InlineFlatBufferArrayAllocator::INLINE_CAPACITY));
    EXPECT_TRUE(UsesInlineStore(allocator, small));
    base->release(base->ctx, &small);

    ibmw_buffer_array_t large{nullptr, 0, 0};
    EXPECT_TRUE(base->reserve(base->ctx, &large, GROWN_COUNT));
    EXPECT_FALSE(UsesInlineStore(allocator, large));
    EXPECT_EQ(large.capacity, GROWN_COUNT);
    base->release(base->ctx, &large);
}

TEST(InlineFlatBufferArrayAllocatorTest, OversizedAllocationFails)
{
    char region[16];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    auto first = base->allocate(base->ctx, &array, 10);
    EXPECT_EQ(first.data, region);
    EXPECT_FALSE(allocator.IsOutOfMemory());
    auto huge = base->allocate(base->ctx, &array, SIZE_MAX - 5);
    EXPECT_EQ(huge.data, nullptr);
    EXPECT_TRUE(allocator.IsOutOfMemory());
    EXPECT_EQ(array.len, 1u);
    // Out of memory is sticky, even for a size that would fit.
    auto small = base->allocate(base->ctx, &array, 1);
    EXPECT_EQ(small.data, nullptr);
    EXPECT_EQ(array.len, 1u);
    base->release(base->ctx, &array);
}

// A null region is out of memory on the first allocation.
TEST(InlineFlatBufferArrayAllocatorTest, NullRegionIsOutOfMemory)
{
    InlineFlatBufferArrayAllocator allocator(nullptr, 0);
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    auto first = base->allocate(base->ctx, &array, 1);
    EXPECT_EQ(first.data, nullptr);
    EXPECT_TRUE(allocator.IsOutOfMemory());
    EXPECT_EQ(array.len, 0u);
    base->release(base->ctx, &array);
}

// The region can be filled exactly, and an empty buffer takes no bytes.
TEST(InlineFlatBufferArrayAllocatorTest, ExactFillAndEmptyBuffer)
{
    char region[8];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    auto empty = base->allocate(base->ctx, &array, 0);
    auto full = base->allocate(base->ctx, &array, sizeof(region));
    EXPECT_EQ(empty.data, region);
    EXPECT_EQ(full.data, region);
    EXPECT_EQ(full.len, sizeof(region));
    EXPECT_FALSE(allocator.IsOutOfMemory());
    EXPECT_EQ(array.len, 2u);
    base->release(base->ctx, &array);
}

// A second array reserved small on the heap still grows by doubling.
TEST(InlineFlatBufferArrayAllocatorTest, SecondArrayGrowsOnHeap)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t first{nullptr, 0, 0};
    ibmw_buffer_array_t second{nullptr, 0, 0};
    base->allocate(base->ctx, &first, TINY_BUFFER);
    EXPECT_TRUE(base->reserve(base->ctx, &second, 1));
    EXPECT_EQ(second.capacity, 1u);
    for (size_t ii = 0; ii < HEAP_COUNT; ++ii) {
        EXPECT_NE(base->allocate(base->ctx, &second, TINY_BUFFER).data, nullptr);
    }
    EXPECT_EQ(second.len, HEAP_COUNT);
    EXPECT_EQ(second.capacity, 4u);
    EXPECT_EQ(second.data[2].data, region + TINY_BUFFER * HEAP_COUNT);
    base->release(base->ctx, &second);
    base->release(base->ctx, &first);
}

// Doubling a capacity above SIZE_MAX / 2 fails and leaves the array unchanged.
TEST(InlineFlatBufferArrayAllocatorTest, CapacityDoublingOverflowFailsCleanly)
{
    char region[16];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_t fake{nullptr, 0};
    const size_t huge = SIZE_MAX / 2 + 1;
    ibmw_buffer_array_t array{&fake, huge, huge};
    auto result = base->allocate(base->ctx, &array, 1);
    EXPECT_EQ(result.data, nullptr);
    EXPECT_EQ(array.data, &fake);
    EXPECT_EQ(array.len, huge);
    EXPECT_EQ(array.capacity, huge);
    EXPECT_FALSE(allocator.IsOutOfMemory());
}

TEST(InlineFlatBufferArrayAllocatorTest, ReuseAfterRelease)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t array{nullptr, 0, 0};
    for (size_t ii = 0; ii < GROWN_COUNT; ++ii) {
        base->allocate(base->ctx, &array, 1);
    }
    EXPECT_FALSE(UsesInlineStore(allocator, array));
    base->release(base->ctx, &array);

    for (int round = 0; round < 2; ++round) {
        auto buf = base->allocate(base->ctx, &array, 1);
        ASSERT_NE(buf.data, nullptr);
        EXPECT_TRUE(UsesInlineStore(allocator, array));
        EXPECT_EQ(array.len, 1u);
        base->release(base->ctx, &array);
    }
}

TEST(InlineFlatBufferArrayAllocatorTest, SecondArrayDoesNotShareInlineStore)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    const auto* base = allocator.NativeHandle();
    ibmw_buffer_array_t first{nullptr, 0, 0};
    ibmw_buffer_array_t second{nullptr, 0, 0};
    base->allocate(base->ctx, &first, SMALL_BUFFER);
    base->allocate(base->ctx, &second, SMALL_BUFFER);
    EXPECT_TRUE(UsesInlineStore(allocator, first));
    EXPECT_FALSE(UsesInlineStore(allocator, second));
    EXPECT_EQ(first.data[0].data, region);
    EXPECT_EQ(second.data[0].data, region + SMALL_BUFFER);
    base->release(base->ctx, &second);
    base->release(base->ctx, &first);
}

TEST(InlineFlatBufferArrayAllocatorTest, BufferArrayReleasesThroughHandle)
{
    char region[REGION_SIZE];
    InlineFlatBufferArrayAllocator allocator(region, sizeof(region));
    {
        BufferArray grown(allocator.NativeHandle());
        for (size_t ii = 0; ii < GROWN_COUNT; ++ii) {
            ASSERT_NE(grown.NewBuffer(1).data, nullptr);
        }
        EXPECT_EQ(grown.BufferSize(), GROWN_COUNT);
    }
    BufferArray reused(allocator.NativeHandle());
    ASSERT_NE(reused.NewBuffer(1).data, nullptr);
    EXPECT_TRUE(UsesInlineStore(allocator, *reused.BufferArrayNativeHandle()));
}

} // namespace ibmw::util
