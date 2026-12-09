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
#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"
#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

PoolSpec MakePoolSpec(const char* name, PayloadPoolKind kind, uint32_t capacity, uint32_t count)
{
    PoolSpec pool;
    pool.name = name;
    pool.kind = kind;
    pool.kindSet = true;
    pool.chunkSize = capacity;
    pool.chunkCount = count;
    return pool;
}

BrokerConfig AllocationConfig(bool fallback = false)
{
    BrokerConfig config;
    config.broker.allowLargerPoolFallback = fallback;
    config.broker.defaultMaxHeldPerSubscriber = 4U;
    config.pools.push_back(MakePoolSpec("general_128", PayloadPoolKind::GENERAL, 128U, 1U));
    config.pools.push_back(MakePoolSpec("specialized_96", PayloadPoolKind::SPECIALIZED, 96U, 1U));
    config.pools.push_back(MakePoolSpec("general_64", PayloadPoolKind::GENERAL, 64U, 1U));
    config.topics.push_back(TopicSpec{"special", "specialized_96"});
    return config;
}

struct RegisteredPublisher {
    uint32_t id{INVALID_PUBLISHER_ID};
    uint32_t slot{INVALID_PUBLISHER_SLOT};
    uint32_t topicId{0U};
    PayloadPoolKind allocationKind{PayloadPoolKind::GENERAL};
    uint32_t maxPayloadSize{0U};
};

RegisteredPublisher RegisterPublisher(PortRegistry& ports, uint32_t runtimeId, const char* topic)
{
    RegisteredPublisher publisher;
    EXPECT_TRUE(ports.RegisterPublisher(runtimeId, topic, "test-publisher", publisher.id, publisher.slot,
                                        publisher.topicId, publisher.allocationKind, publisher.maxPayloadSize));
    return publisher;
}

PublisherLoanResult Loan(MemoryManager& memory, const RegisteredPublisher& registration, uint32_t runtimeId,
                         uint32_t payloadSize)
{
    ChunkSender sender{memory};
    auto& publisher = memory.State()->popo.publisherPorts[registration.slot];
    return sender.LoanChunk(publisher, registration.slot, registration.topicId, runtimeId, registration.id,
                            {payloadSize, 1U});
}

TEST(PopoPoolAllocationTest, SortsGeneralPoolsAndExcludesSpecializedPool)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_order");
    MemoryManager memory{shmName, AllocationConfig()};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    const auto& mepoo = memory.State()->mepoo;
    ASSERT_EQ(mepoo.generalPoolCount, 2U);
    EXPECT_EQ(mepoo.generalPoolIds[0], 2U);
    EXPECT_EQ(mepoo.generalPoolIds[1], 0U);
    EXPECT_EQ(mepoo.payloadPoolStates[1].kind, PayloadPoolKind::SPECIALIZED);
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, GeneralPublisherSelectsSmallestFittingPool)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_select");
    MemoryManager memory{shmName, AllocationConfig()};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};
    const auto publisher = RegisterPublisher(ports, 11U, "ordinary");

    auto small = Loan(memory, publisher, 11U, 48U);
    ASSERT_EQ(small.error, PublisherLoanError::OK);
    ASSERT_NE(small.chunk, nullptr);
    EXPECT_EQ(small.chunk->poolId, 2U);
    ChunkSender sender{memory};
    EXPECT_TRUE(sender.CancelLoan(memory.State()->popo.publisherPorts[publisher.slot], publisher.slot, publisher.id,
                                  *small.chunk));

    auto medium = Loan(memory, publisher, 11U, 80U);
    ASSERT_EQ(medium.error, PublisherLoanError::OK);
    ASSERT_NE(medium.chunk, nullptr);
    EXPECT_EQ(medium.chunk->poolId, 0U);
    EXPECT_TRUE(sender.CancelLoan(memory.State()->popo.publisherPorts[publisher.slot], publisher.slot, publisher.id,
                                  *medium.chunk));

    EXPECT_EQ(Loan(memory, publisher, 11U, 129U).error, PublisherLoanError::PAYLOAD_TOO_LARGE);
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, GeneralPoolDoesNotSpillWhenFallbackIsDisabled)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_strict");
    MemoryManager memory{shmName, AllocationConfig(false)};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};
    const auto publisher = RegisterPublisher(ports, 21U, "ordinary");

    auto first = Loan(memory, publisher, 21U, 32U);
    ASSERT_EQ(first.error, PublisherLoanError::OK);
    EXPECT_EQ(first.chunk->poolId, 2U);
    EXPECT_EQ(Loan(memory, publisher, 21U, 32U).error, PublisherLoanError::OUT_OF_CHUNKS);
    EXPECT_EQ(memory.State()->mepoo.payloadPoolStates[0].usedChunks.load(std::memory_order_relaxed), 0U);

    ChunkSender sender{memory};
    EXPECT_TRUE(sender.CancelLoan(memory.State()->popo.publisherPorts[publisher.slot], publisher.slot, publisher.id,
                                  *first.chunk));
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, GeneralPoolCanSpillWhenFallbackIsEnabled)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_fallback");
    MemoryManager memory{shmName, AllocationConfig(true)};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};
    const auto publisher = RegisterPublisher(ports, 31U, "ordinary");

    auto first = Loan(memory, publisher, 31U, 32U);
    auto second = Loan(memory, publisher, 31U, 32U);
    ASSERT_EQ(first.error, PublisherLoanError::OK);
    ASSERT_EQ(second.error, PublisherLoanError::OK);
    EXPECT_EQ(first.chunk->poolId, 2U);
    EXPECT_EQ(second.chunk->poolId, 0U);

    ChunkSender sender{memory};
    auto& port = memory.State()->popo.publisherPorts[publisher.slot];
    EXPECT_TRUE(sender.CancelLoan(port, publisher.slot, publisher.id, *first.chunk));
    EXPECT_TRUE(sender.CancelLoan(port, publisher.slot, publisher.id, *second.chunk));
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, SpecializedPublisherNeverUsesGeneralPools)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_specialized");
    MemoryManager memory{shmName, AllocationConfig(true)};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};
    const auto publisher = RegisterPublisher(ports, 41U, "special");
    ASSERT_EQ(publisher.allocationKind, PayloadPoolKind::SPECIALIZED);

    auto first = Loan(memory, publisher, 41U, 80U);
    ASSERT_EQ(first.error, PublisherLoanError::OK);
    EXPECT_EQ(first.chunk->poolId, 1U);
    EXPECT_EQ(Loan(memory, publisher, 41U, 80U).error, PublisherLoanError::OUT_OF_CHUNKS);
    EXPECT_EQ(Loan(memory, publisher, 41U, 100U).error, PublisherLoanError::PAYLOAD_TOO_LARGE);

    ChunkSender sender{memory};
    EXPECT_TRUE(sender.CancelLoan(memory.State()->popo.publisherPorts[publisher.slot], publisher.slot, publisher.id,
                                  *first.chunk));
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, SubscriberTakesAndReleasesMixedPoolRefsInOrder)
{
    const auto shmName = test::UniqueShmName("dma_broker_pool_mixed_take");
    MemoryManager memory{shmName, AllocationConfig()};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(62U, "ordinary", subscriberId, subscriberSlot));
    const auto publisher = RegisterPublisher(ports, 61U, "ordinary");
    auto& publisherPort = memory.State()->popo.publisherPorts[publisher.slot];
    ChunkSender sender{memory};

    auto small = Loan(memory, publisher, 61U, 48U);
    auto medium = Loan(memory, publisher, 61U, 80U);
    ASSERT_EQ(small.error, PublisherLoanError::OK);
    ASSERT_EQ(medium.error, PublisherLoanError::OK);
    ASSERT_TRUE(sender.PublishChunk(publisherPort, publisher.slot, publisher.id, *small.chunk, 48U, 1U));
    ASSERT_TRUE(sender.PublishChunk(publisherPort, publisher.slot, publisher.id, *medium.chunk, 80U, 2U));

    auto& subscriberPort = memory.State()->popo.subscriberPorts[subscriberSlot];
    ChunkReceiver receiver{memory};
    const auto first = receiver.TryGet(subscriberPort, subscriberId);
    const auto second = receiver.TryGet(subscriberPort, subscriberId);
    ASSERT_EQ(first.error, SubscriberTakeError::OK);
    ASSERT_EQ(second.error, SubscriberTakeError::OK);
    EXPECT_EQ(first.ref.sequence, 1U);
    EXPECT_EQ(first.ref.poolId, 2U);
    EXPECT_EQ(second.ref.sequence, 2U);
    EXPECT_EQ(second.ref.poolId, 0U);
    EXPECT_TRUE(receiver.Release(subscriberPort, subscriberId, first.ref));
    EXPECT_TRUE(receiver.Release(subscriberPort, subscriberId, second.ref));
    EXPECT_EQ(memory.State()->mepoo.payloadPoolStates[2].usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(memory.State()->mepoo.payloadPoolStates[0].usedChunks.load(std::memory_order_relaxed), 0U);
    test::CleanupShm(shmName);
}

TEST(PopoPoolAllocationTest, RecyclesOnlyDynamicTopicsAfterLastEndpointLeaves)
{
    const auto shmName = test::UniqueShmName("dma_broker_dynamic_topic");
    MemoryManager memory{shmName, AllocationConfig()};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};
    ASSERT_EQ(memory.State()->popo.nTopics, 1U);

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(52U, "ordinary", subscriberId, subscriberSlot));
    const auto publisher = RegisterPublisher(ports, 51U, "ordinary");
    ASSERT_EQ(memory.State()->popo.nTopics, 2U);
    EXPECT_EQ(memory.State()->popo.publisherPorts[publisher.slot].subscriberCount, 1U);

    uint32_t freedChunks = 0U;
    ASSERT_TRUE(ports.UnregisterPublisher(51U, publisher.id, freedChunks));
    EXPECT_EQ(memory.State()->popo.nTopics, 2U);
    ASSERT_TRUE(ports.UnregisterSubscriber(52U, subscriberId, freedChunks));
    EXPECT_EQ(memory.State()->popo.nTopics, 1U);
    EXPECT_FALSE(ports.TopicExists("ordinary"));
    EXPECT_TRUE(ports.TopicExists("special"));
    test::CleanupShm(shmName);
}

} // namespace
