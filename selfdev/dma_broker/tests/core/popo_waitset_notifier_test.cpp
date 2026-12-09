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
#include "dma_broker/internal/popo/waitset/wait_set_control.h"
#include "dma_broker/internal/popo/waitset/wait_set_notifier.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "test_helpers.h"

#include <atomic>
#include <string>

#include <gtest/gtest.h>
#include <semaphore.h>

namespace {
using namespace dma_broker;

uint32_t PushWithNotification(SubscriberPortData& subscriber, WaitSetNotifier& notifier, ChunkRef ref) noexcept
{
    const auto prepared = notifier.PrepareNotification(subscriber);
    ref.waitsetNotifyNs = prepared.timestampNs;
    SubscriberChunkQueue::PushTicket ticket{};
    subscriber.chunkQueue.Push(ref, [](const ChunkRef&) {}, ticket);
    notifier.PostPrepared(subscriber, prepared);
    return ticket.entryIndex;
}

class PopoWaitSetNotifierTest : public ::testing::Test {
public:
    void SetUp() override
    {
        shmName = test::UniqueShmName("dma_broker_waitset_notifier");
        cfg = test::MakeBrokerConfig();
    }

    void TearDown() override { test::CleanupShm(shmName); }

    std::string shmName;
    BrokerConfig cfg{};
};

TEST_F(PopoWaitSetNotifierTest, MarksAttachedWaitSetAndPostsOnceWhileActive)
{
    constexpr uint32_t waitsetRuntimeId = 61U;
    constexpr uint32_t subscriberRuntimeId = 62U;
    constexpr uint32_t attachmentIndex = 4U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    auto* state = memory.State();
    ASSERT_NE(state, nullptr);
    auto& subscriber = state->popo.subscriberPorts[subscriberSlot];
    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);

    WaitSetNotifier notifier{memory};
    const uint32_t firstIndex = PushWithNotification(subscriber, notifier, ChunkRef{1U, 0U, 0U, 16U, 7U});

    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);
    EXPECT_EQ(waitset->attachmentKinds[attachmentIndex].load(std::memory_order_acquire),
              static_cast<uint8_t>(WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA));
    EXPECT_EQ(waitset->attachmentIds[attachmentIndex].load(std::memory_order_acquire), subscriberId);
    EXPECT_GT(subscriber.chunkQueue.EntrySnapshot(firstIndex).waitsetNotifyNs, 0U);
    EXPECT_EQ(sem_trywait(&waitset->notify), 0);

    const uint32_t secondIndex = PushWithNotification(subscriber, notifier, ChunkRef{2U, 0U, 1U, 16U, 8U});
    EXPECT_GT(subscriber.chunkQueue.EntrySnapshot(secondIndex).waitsetNotifyNs, 0U);
    EXPECT_NE(sem_trywait(&waitset->notify), 0);

    control.Release(waitsetId, waitsetSlot);
}

TEST_F(PopoWaitSetNotifierTest, IgnoresInvalidAttachment)
{
    constexpr uint32_t subscriberRuntimeId = 72U;
    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    WaitSetNotifier notifier{memory};
    const uint32_t index = PushWithNotification(subscriber, notifier, ChunkRef{2U, 0U, 1U, 16U, 8U});
    EXPECT_EQ(subscriber.chunkQueue.EntrySnapshot(index).waitsetNotifyNs, 0U);
}

TEST_F(PopoWaitSetNotifierTest, PostsWhenAttachmentIsInstalledBetweenPrepareAndPush)
{
    constexpr uint32_t waitsetRuntimeId = 73U;
    constexpr uint32_t subscriberRuntimeId = 74U;
    constexpr uint32_t attachmentIndex = 3U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    WaitSetNotifier notifier{memory};
    const auto preparedBeforeAttach = notifier.PrepareNotification(subscriber);
    ASSERT_FALSE(preparedBeforeAttach.Valid());

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    SubscriberChunkQueue::PushTicket ticket{};
    ASSERT_TRUE(subscriber.chunkQueue.Push(ChunkRef{4U, 0U, 3U, 16U, 10U}, [](const ChunkRef&) {}, ticket));
    notifier.PostPrepared(subscriber, preparedBeforeAttach);

    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);
    EXPECT_EQ(sem_trywait(&waitset->notify), 0);

    control.Release(waitsetId, waitsetSlot);
}

TEST_F(PopoWaitSetNotifierTest, ResetClearsActiveNotificationOnlyWhenQueueIsDrained)
{
    constexpr uint32_t waitsetRuntimeId = 81U;
    constexpr uint32_t subscriberRuntimeId = 82U;
    constexpr uint32_t attachmentIndex = 6U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    WaitSetNotifier notifier{memory};

    PushWithNotification(subscriber, notifier, ChunkRef{3U, 0U, 2U, 16U, 9U});
    notifier.ResetIfQueueDrained(subscriber);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);

    ChunkRef poppedRef{};
    ASSERT_TRUE(subscriber.chunkQueue.TryPop(poppedRef));
    notifier.ResetIfQueueDrained(subscriber);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 0U);

    control.Release(waitsetId, waitsetSlot);
}

TEST_F(PopoWaitSetNotifierTest, ResetIgnoresMismatchedBinding)
{
    constexpr uint32_t waitsetRuntimeId = 91U;
    constexpr uint32_t subscriberRuntimeId = 92U;
    constexpr uint32_t attachmentIndex = 2U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    auto& subscriber = memory.State()->popo.subscriberPorts[subscriberSlot];
    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    WaitSetNotifier notifier{memory};

    subscriber.waitsetBinding.store(PackWaitSetBinding(waitsetId + 1U, waitsetSlot, attachmentIndex),
                                    std::memory_order_release);
    waitset->activeNotifications[attachmentIndex].store(1U, std::memory_order_release);
    notifier.ResetIfQueueDrained(subscriber);

    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);
    subscriber.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_release);
    control.Release(waitsetId, waitsetSlot);
}

} // namespace
