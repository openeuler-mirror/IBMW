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

#include "dma_broker/internal/popo/ports/subscriber_chunk_queue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

ChunkRef MakeRef(uint32_t managementId, uint64_t sequence) noexcept
{
    return ChunkRef{managementId, 0U, managementId, 16U, sequence};
}

TEST(PopoSubscriberChunkQueueTest, PreservesFifoOrder)
{
    SubscriberChunkQueue queue;
    queue.Reset();

    for (uint32_t i = 0U; i < 8U; ++i) {
        SubscriberChunkQueue::PushTicket ticket{};
        ASSERT_TRUE(queue.TryPush(MakeRef(i, i + 1U), ticket));
    }

    EXPECT_EQ(queue.Size(), 8U);
    for (uint32_t i = 0U; i < 8U; ++i) {
        ChunkRef ref{};
        ASSERT_TRUE(queue.TryPop(ref));
        EXPECT_EQ(ref.managementId, i);
        EXPECT_EQ(ref.sequence, i + 1U);
    }
    EXPECT_TRUE(queue.Empty());
}

TEST(PopoSubscriberChunkQueueTest, DropsOldestWhenCapacityIsExceeded)
{
    SubscriberChunkQueue queue;
    queue.Reset();
    std::vector<uint64_t> dropped;

    constexpr uint32_t extraItems = 6U;
    for (uint32_t i = 0U; i < SUBSCRIBER_QUEUE_CAPACITY + extraItems; ++i) {
        SubscriberChunkQueue::PushTicket ticket{};
        ASSERT_TRUE(queue.Push(
            MakeRef(i, i + 1U), [&dropped](const ChunkRef& ref) { dropped.push_back(ref.sequence); }, ticket));
    }

    ASSERT_EQ(dropped.size(), extraItems);
    for (uint32_t i = 0U; i < extraItems; ++i) {
        EXPECT_EQ(dropped[i], i + 1U);
    }
    EXPECT_TRUE(queue.HasLostChunks());
    EXPECT_EQ(queue.Size(), SUBSCRIBER_QUEUE_CAPACITY);

    for (uint32_t i = extraItems; i < SUBSCRIBER_QUEUE_CAPACITY + extraItems; ++i) {
        ChunkRef ref{};
        ASSERT_TRUE(queue.TryPop(ref));
        EXPECT_EQ(ref.sequence, i + 1U);
    }
}

TEST(PopoSubscriberChunkQueueTest, SupportsConcurrentProducersAndOneConsumer)
{
    SubscriberChunkQueue queue;
    queue.Reset();

    constexpr uint32_t producerCount = 4U;
    constexpr uint32_t itemsPerProducer = 2000U;
    constexpr uint32_t totalItems = producerCount * itemsPerProducer;
    std::atomic<uint32_t> ready{0U};
    std::atomic<bool> start{false};
    std::vector<std::thread> producers;

    for (uint32_t producer = 0U; producer < producerCount; ++producer) {
        producers.emplace_back([producer, &ready, &start, &queue] {
            ready.fetch_add(1U, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (uint32_t item = 0U; item < itemsPerProducer; ++item) {
                const uint32_t id = producer * itemsPerProducer + item;
                SubscriberChunkQueue::PushTicket ticket{};
                while (!queue.TryPush(MakeRef(id, id + 1U), ticket)) {
                    std::this_thread::yield();
                }
            }
        });
    }

    while (ready.load(std::memory_order_acquire) != producerCount) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);

    std::vector<bool> seen(totalItems, false);
    uint32_t consumed = 0U;
    while (consumed < totalItems) {
        ChunkRef ref{};
        if (!queue.TryPop(ref)) {
            std::this_thread::yield();
            continue;
        }
        ASSERT_LT(ref.managementId, totalItems);
        EXPECT_FALSE(seen[ref.managementId]);
        seen[ref.managementId] = true;
        ++consumed;
    }

    for (auto& producer : producers) {
        producer.join();
    }
    EXPECT_TRUE(queue.Empty());
}

template <class Account>
void StartAndDrainProducers(SubscriberChunkQueue& queue, std::atomic<bool>& start, const std::atomic<uint32_t>& ready,
                            const std::atomic<uint32_t>& finished, uint32_t producerCount, const Account& account)
{
    while (ready.load(std::memory_order_acquire) != producerCount) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);

    while (finished.load(std::memory_order_acquire) != producerCount || !queue.Empty()) {
        ChunkRef ref{};
        if (queue.TryPop(ref)) {
            account(ref, false);
            std::this_thread::yield();
        } else {
            std::this_thread::yield();
        }
    }
}

TEST(PopoSubscriberChunkQueueTest, AccountsForEveryChunkDuringConcurrentDropOldestPressure)
{
    SubscriberChunkQueue queue;

    constexpr uint32_t producerCount = 4U;
    constexpr uint32_t itemsPerProducer = 2000U;
    constexpr uint32_t totalItems = producerCount * itemsPerProducer;
    std::array<std::atomic<uint32_t>, totalItems> accounted{};
    std::atomic<uint32_t> ready{0U};
    std::atomic<uint32_t> finished{0U};
    std::atomic<uint32_t> dropped{0U};
    std::atomic<bool> start{false};
    std::atomic<bool> invalidRef{false};
    std::vector<std::thread> producers;

    auto account = [&invalidRef, &accounted, &dropped](const ChunkRef& ref, bool wasDropped) {
        if (ref.managementId >= totalItems) {
            invalidRef.store(true, std::memory_order_relaxed);
            return;
        }
        accounted[ref.managementId].fetch_add(1U, std::memory_order_relaxed);
        if (wasDropped) {
            dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    };

    for (uint32_t producer = 0U; producer < producerCount; ++producer) {
        producers.emplace_back([producer, &ready, &start, &queue, &account, &finished] {
            ready.fetch_add(1U, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (uint32_t item = 0U; item < itemsPerProducer; ++item) {
                const uint32_t id = producer * itemsPerProducer + item;
                SubscriberChunkQueue::PushTicket ticket{};
                queue.Push(MakeRef(id, id + 1U), [&account](const ChunkRef& ref) { account(ref, true); }, ticket);
            }
            finished.fetch_add(1U, std::memory_order_release);
        });
    }

    StartAndDrainProducers(queue, start, ready, finished, producerCount, account);

    for (auto& producer : producers) {
        producer.join();
    }

    EXPECT_FALSE(invalidRef.load(std::memory_order_relaxed));
    EXPECT_GT(dropped.load(std::memory_order_relaxed), 0U);
    for (const auto& count : accounted) {
        EXPECT_EQ(count.load(std::memory_order_relaxed), 1U);
    }
    EXPECT_TRUE(queue.Empty());
}

} // namespace
