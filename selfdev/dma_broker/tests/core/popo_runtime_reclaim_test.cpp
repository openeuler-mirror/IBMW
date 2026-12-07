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
#include "dma_broker/internal/popo/building_blocks/chunk_distributor.h"
#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"
#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "dma_broker/internal/sync/process_shared_mutex.h"
#include "test_helpers.h"

#include <atomic>
#include <thread>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

bool RegisterPublisherForTest(PortRegistry& ports, uint32_t runtimeId, const std::string& topic,
                              const std::string& publisherName, uint32_t& publisherId, uint32_t& publisherSlot,
                              uint32_t& topicId, uint32_t& poolId, uint32_t& chunkSize)
{
    PayloadPoolKind allocationKind = PayloadPoolKind::GENERAL;
    const bool registered = ports.RegisterPublisher(runtimeId, topic, publisherName, publisherId, publisherSlot,
                                                    topicId, allocationKind, chunkSize);
    poolId = 0U;
    return registered && allocationKind == PayloadPoolKind::GENERAL;
}

PublisherLoanResult LoanChunkForTest(ChunkSender& sender, PublisherPortData& publisher, uint32_t publisherSlot,
                                     uint32_t topicId, uint32_t runtimeId, uint32_t publisherId)
{
    return sender.LoanChunk(publisher, publisherSlot, topicId, runtimeId, publisherId, {16U, 1U});
}

class PopoRuntimeReclaimTest : public ::testing::Test {
public:
    void SetUp() override
    {
        shmName = test::UniqueShmName("dma_broker_popo");
        cfg = test::MakeBrokerConfig();
    }

    void TearDown() override { test::CleanupShm(shmName); }

    std::string shmName;
    BrokerConfig cfg{};
};

TEST_F(PopoRuntimeReclaimTest, ReclaimRuntimeRecyclesOwnerChunkMissingFromPublisherLoanedList)
{
    constexpr uint32_t runtimeId = 11U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, runtimeId, "camera", "pub", publisherId, publisherSlot, topicId, poolId,
                                         chunkSize));

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    const LoanContext context{
        runtimeId, LoanOwnerKind::PUBLISHER, publisherId, publisherSlot, topicId,
    };
    ChunkHeader* chunk = pool->GetChunk(context);
    ASSERT_NE(chunk, nullptr);
    auto* management = pool->ManagementAt(chunk->chunkId);
    ASSERT_NE(management, nullptr);

    ASSERT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 1U);
    ASSERT_EQ(memory.State()->popo.publisherPorts[publisherSlot].loanedCount, 0U);
    ASSERT_EQ(management->loanOwnerRuntimeId.load(std::memory_order_acquire), runtimeId);
    ASSERT_EQ(management->state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));

    EXPECT_EQ(ports.ReclaimRuntime(runtimeId), 1U);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(pool->State()->chunksReclaimed.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(management->state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
    EXPECT_EQ(management->loanOwnerRuntimeId.load(std::memory_order_acquire), INVALID_RUNTIME_ID);
}

TEST_F(PopoRuntimeReclaimTest, ChunkSenderReclaimsPublisherLoanedChunks)
{
    constexpr uint32_t runtimeId = 21U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, runtimeId, "camera", "pub", publisherId, publisherSlot, topicId, poolId,
                                         chunkSize));

    ChunkSender sender{memory};
    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, runtimeId, publisherId);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    auto* management = pool->ManagementAt(loan.chunk->chunkId);
    ASSERT_NE(management, nullptr);

    ASSERT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 1U);
    ASSERT_EQ(publisher.loanedCount, 1U);
    ASSERT_EQ(publisher.loanedManagementIds[0U], management->managementId);

    LockProcessSharedMutex(publisher.mutex);
    const uint32_t freedChunks = sender.ReclaimPublisherLoansLocked(publisher, runtimeId);
    UnlockProcessSharedMutex(publisher.mutex);

    EXPECT_EQ(freedChunks, 1U);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(pool->State()->chunksReclaimed.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(publisher.loanedCount, 0U);
    EXPECT_EQ(publisher.loanedManagementIds[0U], INVALID_CHUNK_MANAGEMENT_ID);
    EXPECT_EQ(management->state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
    EXPECT_EQ(management->loanOwnerRuntimeId.load(std::memory_order_acquire), INVALID_RUNTIME_ID);
}

TEST_F(PopoRuntimeReclaimTest, UnregisterPublisherReclaimsLoanedChunksAndFreesSlot)
{
    constexpr uint32_t runtimeId = 24U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, runtimeId, "camera", "pub", publisherId, publisherSlot, topicId, poolId,
                                         chunkSize));

    ChunkSender sender{memory};
    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, runtimeId, publisherId);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    auto* management = pool->ManagementAt(loan.chunk->chunkId);
    ASSERT_NE(management, nullptr);

    ASSERT_EQ(ports.ActivePublishers(), 1U);
    ASSERT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 1U);
    ASSERT_EQ(publisher.loanedCount, 1U);
    ASSERT_EQ(management->state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT));

    uint32_t freedChunks = 0U;
    ASSERT_TRUE(ports.UnregisterPublisher(runtimeId, publisherId, freedChunks));

    EXPECT_EQ(freedChunks, 1U);
    EXPECT_EQ(ports.ActivePublishers(), 0U);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(pool->State()->chunksReclaimed.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(publisher.active, 0U);
    EXPECT_EQ(publisher.publisherId, 0U);
    EXPECT_EQ(publisher.ownerRuntimeId, INVALID_RUNTIME_ID);
    EXPECT_EQ(publisher.loanedCount, 0U);
    EXPECT_EQ(management->state.load(std::memory_order_acquire), static_cast<uint32_t>(ChunkState::FREE));
    EXPECT_EQ(management->loanOwnerRuntimeId.load(std::memory_order_acquire), INVALID_RUNTIME_ID);

    uint32_t secondPublisherId = INVALID_PUBLISHER_ID;
    uint32_t secondPublisherSlot = INVALID_PUBLISHER_SLOT;
    ASSERT_TRUE(RegisterPublisherForTest(ports, runtimeId, "camera", "pub2", secondPublisherId, secondPublisherSlot,
                                         topicId, poolId, chunkSize));
    EXPECT_EQ(secondPublisherSlot, publisherSlot);
    EXPECT_EQ(ports.ActivePublishers(), 1U);
}

TEST_F(PopoRuntimeReclaimTest, RecreatedPublisherKeepsExistingSubscriberMatched)
{
    constexpr uint32_t publisherRuntimeId = 25U;
    constexpr uint32_t subscriberRuntimeId = 26U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub", publisherId, publisherSlot,
                                         topicId, poolId, chunkSize));

    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    ASSERT_EQ(publisher.subscriberCount, 1U);
    ASSERT_EQ(publisher.subscriberSlots[0U], subscriberSlot);
    ASSERT_EQ(publisher.subscriberIds[0U], subscriberId);

    uint32_t freedChunks = 0U;
    ASSERT_TRUE(ports.UnregisterPublisher(publisherRuntimeId, publisherId, freedChunks));
    EXPECT_EQ(freedChunks, 0U);
    EXPECT_EQ(ports.ActivePublishers(), 0U);

    uint32_t secondPublisherId = INVALID_PUBLISHER_ID;
    uint32_t secondPublisherSlot = INVALID_PUBLISHER_SLOT;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub2", secondPublisherId,
                                         secondPublisherSlot, topicId, poolId, chunkSize));

    auto& secondPublisher = memory.State()->popo.publisherPorts[secondPublisherSlot];
    EXPECT_EQ(secondPublisher.subscriberCount, 1U);
    EXPECT_EQ(secondPublisher.subscriberSlots[0U], subscriberSlot);
    EXPECT_EQ(secondPublisher.subscriberIds[0U], subscriberId);
}

TEST_F(PopoRuntimeReclaimTest, ChunkReceiverReclaimsQueuedAndHeldSubscriberChunks)
{
    constexpr uint32_t publisherRuntimeId = 31U;
    constexpr uint32_t subscriberRuntimeId = 32U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub", publisherId, publisherSlot,
                                         topicId, poolId, chunkSize));

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    ChunkSender sender{memory};
    ChunkReceiver receiver{memory};
    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    for (uint64_t sequence = 1U; sequence <= 2U; ++sequence) {
        auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, publisherRuntimeId, publisherId);
        ASSERT_EQ(loan.error, PublisherLoanError::OK);
        ASSERT_NE(loan.chunk, nullptr);
        ASSERT_TRUE(sender.PublishChunk(publisher, publisherSlot, publisherId, *loan.chunk, 16U, sequence));
    }

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    ASSERT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 2U);
    ASSERT_EQ(subscriber.chunkQueue.Size(), 2U);

    const auto take = receiver.TryGet(subscriber, subscriberId);
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    ASSERT_EQ(subscriber.chunkQueue.Size(), 1U);
    ASSERT_EQ(subscriber.usedChunks.Size(), 1U);
    ASSERT_EQ(subscriber.userHeld.load(std::memory_order_relaxed), 1U);

    const uint32_t freedChunks = receiver.ReclaimSubscriberChunks(subscriber);

    EXPECT_EQ(freedChunks, 2U);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(pool->State()->chunksReclaimed.load(std::memory_order_relaxed), 2U);
    EXPECT_EQ(subscriber.chunkQueue.Size(), 0U);
    EXPECT_TRUE(subscriber.chunkQueue.Empty());
    EXPECT_EQ(subscriber.usedChunks.Size(), 0U);
    EXPECT_EQ(subscriber.userHeld.load(std::memory_order_relaxed), 0U);
}

TEST_F(PopoRuntimeReclaimTest, ChunkReceiverReleasesTakenChunkByPayload)
{
    constexpr uint32_t publisherRuntimeId = 33U;
    constexpr uint32_t subscriberRuntimeId = 34U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub", publisherId, publisherSlot,
                                         topicId, poolId, chunkSize));

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    ChunkSender sender{memory};
    auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, publisherRuntimeId, publisherId);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);
    ASSERT_TRUE(sender.PublishChunk(publisher, publisherSlot, publisherId, *loan.chunk, 16U, 9U));

    ChunkReceiver receiver{memory};
    const auto take = receiver.TryGet(subscriber, subscriberId);
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    ASSERT_EQ(subscriber.usedChunks.Size(), 1U);
    const auto* payload = memory.Payload(take.ref);
    ASSERT_NE(payload, nullptr);

    EXPECT_FALSE(receiver.Release(subscriber, subscriberId, payload + 1U));
    EXPECT_EQ(subscriber.usedChunks.Size(), 1U);
    EXPECT_TRUE(receiver.Release(subscriber, subscriberId, payload));
    EXPECT_EQ(subscriber.usedChunks.Size(), 0U);
    EXPECT_FALSE(receiver.Release(subscriber, subscriberId, payload));

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
}

bool WaitForClosing(const SubscriberPortData& subscriber)
{
    for (uint32_t attempt = 0U; attempt < 1000000U; ++attempt) {
        if (subscriber.lifecycle.load(std::memory_order_acquire) ==
            static_cast<uint32_t>(SubscriberPortLifecycle::CLOSING)) {
            return true;
        }
        std::this_thread::yield();
    }
    return false;
}

struct PublishAndUnregisterResult {
    bool observedClosing;
    bool publishResult;
    bool unregisterResult;
    uint32_t freedChunks;
};

PublishAndUnregisterResult PublishWhileUnregistering(PortRegistry& ports, uint32_t firstSubscriberRuntimeId,
                                                     uint32_t firstSubscriberId, SubscriberPortData& firstSubscriber,
                                                     ChunkSender& sender, PublisherPortData& publisher,
                                                     uint32_t publisherSlot, uint32_t publisherId, ChunkHeader& chunk)
{
    LockProcessSharedMutex(publisher.mutex);
    bool publishResult = false;
    bool unregisterResult = false;
    uint32_t unregisterFreedChunks = 0U;
    std::atomic<bool> publishStarted{false};
    std::thread publisherThread(
        [&publishStarted, &publishResult, &sender, &publisher, &publisherSlot, &publisherId, &chunk] {
            publishStarted.store(true, std::memory_order_release);
            publishResult = sender.PublishChunk(publisher, publisherSlot, publisherId, chunk, 16U, 1U);
        });
    while (!publishStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::thread unregisterThread(
        [&unregisterResult, &ports, &firstSubscriberId, &unregisterFreedChunks, firstSubscriberRuntimeId] {
            unregisterResult =
                ports.UnregisterSubscriber(firstSubscriberRuntimeId, firstSubscriberId, unregisterFreedChunks);
        });

    const bool observedClosing = WaitForClosing(firstSubscriber);
    UnlockProcessSharedMutex(publisher.mutex);
    publisherThread.join();
    unregisterThread.join();
    return {observedClosing, publishResult, unregisterResult, unregisterFreedChunks};
}

void ExpectStaleTargetRejected(MemoryManager& memory, uint32_t poolId, PayloadPoolState& poolState,
                               SubscriberPortData& secondSubscriber, uint32_t secondSubscriberSlot,
                               uint32_t firstSubscriberId, uint32_t firstGeneration)
{
    FanoutTargetSnapshot staleSnapshot{};
    staleSnapshot.count = 1U;
    staleSnapshot.ports[0U] = &secondSubscriber;
    staleSnapshot.slots[0U] = secondSubscriberSlot;
    staleSnapshot.subscriberIds[0U] = firstSubscriberId;
    staleSnapshot.subscriberGenerations[0U] = firstGeneration;
    ChunkDistributor distributor{memory};
    uint32_t rejectedTargets = 0U;
    EXPECT_EQ(distributor.DeliverToSnapshotTargets(staleSnapshot, ChunkRef{0U, poolId, 0U, 16U, 1U}, poolState,
                                                   rejectedTargets),
              0U);
    EXPECT_EQ(rejectedTargets, 1U);
    EXPECT_TRUE(secondSubscriber.chunkQueue.Empty());
}

void ExpectCurrentSubscriberReceivesFrame(MemoryManager& memory, ChunkSender& sender, PublisherPortData& publisher,
                                          uint32_t publisherSlot, uint32_t topicId, uint32_t publisherRuntimeId,
                                          uint32_t publisherId, SubscriberPortData& secondSubscriber,
                                          uint32_t secondSubscriberId)
{
    auto secondLoan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, publisherRuntimeId, publisherId);
    ASSERT_EQ(secondLoan.error, PublisherLoanError::OK);
    ASSERT_NE(secondLoan.chunk, nullptr);
    ASSERT_TRUE(sender.PublishChunk(publisher, publisherSlot, publisherId, *secondLoan.chunk, 16U, 2U));

    ChunkReceiver receiver{memory};
    const auto take = receiver.TryGet(secondSubscriber, secondSubscriberId);
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    EXPECT_EQ(take.ref.sequence, 2U);
    EXPECT_TRUE(receiver.Release(secondSubscriber, secondSubscriberId, take.ref));
}

struct SubscriberIdentity {
    uint32_t id;
    uint32_t slot;
    uint32_t generation;
};

void CheckReusedSubscriberSlot(MemoryManager& memory, PortRegistry& ports, ChunkSender& sender,
                               PublisherPortData& publisher, uint32_t publisherSlot, uint32_t topicId,
                               uint32_t publisherRuntimeId, uint32_t publisherId, uint32_t poolId,
                               SubscriberIdentity previous)
{
    constexpr uint32_t secondSubscriberRuntimeId = 43U;
    auto* state = memory.State();
    uint32_t secondSubscriberId = 0U;
    uint32_t secondSubscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(
        ports.RegisterSubscriber(secondSubscriberRuntimeId, "camera", secondSubscriberId, secondSubscriberSlot));
    ASSERT_EQ(secondSubscriberSlot, previous.slot);
    auto& secondSubscriber = state->popo.subscriberPorts[secondSubscriberSlot];
    const uint32_t secondGeneration = secondSubscriber.generation.load(std::memory_order_acquire);
    EXPECT_NE(secondSubscriberId, previous.id);
    EXPECT_NE(secondGeneration, previous.generation);
    EXPECT_TRUE(secondSubscriber.chunkQueue.Empty());

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    ExpectStaleTargetRejected(memory, poolId, *pool->State(), secondSubscriber, secondSubscriberSlot, previous.id,
                              previous.generation);

    ASSERT_EQ(publisher.subscriberCount, 1U);
    EXPECT_EQ(publisher.subscriberIds[0U], secondSubscriberId);
    EXPECT_EQ(publisher.subscriberGenerations[0U], secondGeneration);

    ASSERT_NO_FATAL_FAILURE(ExpectCurrentSubscriberReceivesFrame(memory, sender, publisher, publisherSlot, topicId,
                                                                 publisherRuntimeId, publisherId, secondSubscriber,
                                                                 secondSubscriberId));
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
}

TEST_F(PopoRuntimeReclaimTest, ConcurrentPublishAndUnregisterCannotLeakIntoReusedSubscriberSlot)
{
    constexpr uint32_t publisherRuntimeId = 41U;
    constexpr uint32_t firstSubscriberRuntimeId = 42U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub", publisherId, publisherSlot,
                                         topicId, poolId, chunkSize));

    uint32_t firstSubscriberId = 0U;
    uint32_t firstSubscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(firstSubscriberRuntimeId, "camera", firstSubscriberId, firstSubscriberSlot));

    auto* state = memory.State();
    ASSERT_NE(state, nullptr);
    auto& publisher = state->popo.publisherPorts[publisherSlot];
    auto& firstSubscriber = state->popo.subscriberPorts[firstSubscriberSlot];
    const uint32_t firstGeneration = firstSubscriber.generation.load(std::memory_order_acquire);

    ChunkSender sender{memory};
    auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, publisherRuntimeId, publisherId);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);

    const auto race = PublishWhileUnregistering(ports, firstSubscriberRuntimeId, firstSubscriberId, firstSubscriber,
                                                sender, publisher, publisherSlot, publisherId, *loan.chunk);
    ASSERT_TRUE(race.observedClosing);
    ASSERT_TRUE(race.publishResult);
    ASSERT_TRUE(race.unregisterResult);
    EXPECT_EQ(race.freedChunks, 0U);
    EXPECT_EQ(firstSubscriber.lifecycle.load(std::memory_order_acquire),
              static_cast<uint32_t>(SubscriberPortLifecycle::FREE));
    EXPECT_TRUE(firstSubscriber.chunkQueue.Empty());

    ASSERT_NO_FATAL_FAILURE(CheckReusedSubscriberSlot(memory, ports, sender, publisher, publisherSlot, topicId,
                                                      publisherRuntimeId, publisherId, poolId,
                                                      {firstSubscriberId, firstSubscriberSlot, firstGeneration}));
}

TEST_F(PopoRuntimeReclaimTest, RuntimeDeathReclaimsChunkHeldBySubscriber)
{
    constexpr uint32_t publisherRuntimeId = 51U;
    constexpr uint32_t subscriberRuntimeId = 52U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t publisherId = INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    uint32_t poolId = INVALID_POOL_ID;
    uint32_t chunkSize = 0U;
    ASSERT_TRUE(RegisterPublisherForTest(ports, publisherRuntimeId, "camera", "pub", publisherId, publisherSlot,
                                         topicId, poolId, chunkSize));

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    auto& publisher = memory.State()->popo.publisherPorts[publisherSlot];
    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    ChunkSender sender{memory};
    auto loan = LoanChunkForTest(sender, publisher, publisherSlot, topicId, publisherRuntimeId, publisherId);
    ASSERT_EQ(loan.error, PublisherLoanError::OK);
    ASSERT_NE(loan.chunk, nullptr);
    ASSERT_TRUE(sender.PublishChunk(publisher, publisherSlot, publisherId, *loan.chunk, 16U, 1U));

    ChunkReceiver receiver{memory};
    const auto take = receiver.TryGet(subscriber, subscriberId);
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    ASSERT_EQ(subscriber.usedChunks.Size(), 1U);

    auto* pool = memory.GetMemPool(poolId);
    ASSERT_NE(pool, nullptr);
    EXPECT_EQ(ports.ReclaimRuntime(subscriberRuntimeId), 1U);
    EXPECT_EQ(pool->State()->usedChunks.load(std::memory_order_relaxed), 0U);
    EXPECT_EQ(subscriber.lifecycle.load(std::memory_order_acquire),
              static_cast<uint32_t>(SubscriberPortLifecycle::FREE));
    EXPECT_FALSE(receiver.Release(subscriber, subscriberId, take.ref));
}

} // namespace
