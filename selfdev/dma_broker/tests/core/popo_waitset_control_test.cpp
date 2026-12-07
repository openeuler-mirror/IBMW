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
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "test_helpers.h"

#include <atomic>
#include <string>

#include <gtest/gtest.h>
#include <semaphore.h>

namespace {
using namespace dma_broker;

class PopoWaitSetControlTest : public ::testing::Test {
public:
    void SetUp() override
    {
        shmName = test::UniqueShmName("dma_broker_waitset_control");
        cfg = test::MakeBrokerConfig();
    }

    void TearDown() override { test::CleanupShm(shmName); }

    std::string shmName;
    BrokerConfig cfg{};
};

TEST_F(PopoWaitSetControlTest, AllocateAttachDetachAndReleaseUpdateBothSides)
{
    constexpr uint32_t waitsetRuntimeId = 41U;
    constexpr uint32_t subscriberRuntimeId = 42U;
    constexpr uint32_t attachmentIndex = 3U;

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

    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    EXPECT_EQ(waitset->active.load(std::memory_order_acquire), 1U);
    EXPECT_EQ(waitset->waitsetId.load(std::memory_order_acquire), waitsetId);
    EXPECT_EQ(waitset->ownerRuntimeId, waitsetRuntimeId);

    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    auto* state = memory.State();
    ASSERT_NE(state, nullptr);
    auto& subscriber = state->popo.subscriberPorts[subscriberSlot];
    EXPECT_EQ(waitset->attachmentKinds[attachmentIndex].load(std::memory_order_acquire),
              static_cast<uint8_t>(WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA));
    EXPECT_EQ(waitset->attachmentIds[attachmentIndex].load(std::memory_order_acquire), subscriberId);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 0U);
    const auto binding = UnpackWaitSetBinding(subscriber.waitsetBinding.load(std::memory_order_acquire));
    EXPECT_EQ(binding.waitsetId, waitsetId);
    EXPECT_EQ(binding.waitsetSlot, waitsetSlot);
    EXPECT_EQ(binding.waitsetIndex, attachmentIndex);

    control.DetachAll(waitsetId, waitsetSlot);

    EXPECT_EQ(waitset->attachmentKinds[attachmentIndex].load(std::memory_order_acquire),
              static_cast<uint8_t>(WaitSetAttachmentKind::NONE));
    EXPECT_EQ(waitset->attachmentIds[attachmentIndex].load(std::memory_order_acquire), 0U);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 0U);
    EXPECT_EQ(subscriber.waitsetBinding.load(std::memory_order_acquire), NO_WAITSET_BINDING);

    const uint32_t releasedWaitsetSlot = waitsetSlot;
    control.Release(waitsetId, waitsetSlot);

    EXPECT_EQ(waitsetId, INVALID_WAITSET_ID);
    EXPECT_EQ(waitsetSlot, INVALID_WAITSET_SLOT);
    const auto& releasedWaitset = state->popo.waitsets[releasedWaitsetSlot];
    EXPECT_EQ(releasedWaitset.active.load(std::memory_order_acquire), 0U);
    EXPECT_EQ(releasedWaitset.waitsetId.load(std::memory_order_acquire), INVALID_WAITSET_ID);
    EXPECT_EQ(releasedWaitset.ownerRuntimeId, INVALID_RUNTIME_ID);
}

TEST_F(PopoWaitSetControlTest, AttachSubscriberWithPendingDataMarksNotificationReady)
{
    constexpr uint32_t waitsetRuntimeId = 51U;
    constexpr uint32_t subscriberRuntimeId = 52U;
    constexpr uint32_t attachmentIndex = 5U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
    ASSERT_TRUE(ports.RegisterSubscriber(subscriberRuntimeId, "camera", subscriberId, subscriberSlot));

    auto* state = memory.State();
    ASSERT_NE(state, nullptr);
    auto& subscriber = state->popo.subscriberPorts[subscriberSlot];
    SubscriberChunkQueue::PushTicket ticket{};
    ASSERT_TRUE(subscriber.chunkQueue.Push(ChunkRef{1U, 0U, 0U, 16U, 1U}, [](const ChunkRef&) {}, ticket));

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachSubscriber(waitsetId, waitsetSlot, subscriberId, attachmentIndex));

    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    EXPECT_EQ(waitset->attachmentKinds[attachmentIndex].load(std::memory_order_acquire),
              static_cast<uint8_t>(WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA));
    EXPECT_EQ(waitset->attachmentIds[attachmentIndex].load(std::memory_order_acquire), subscriberId);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);
    EXPECT_EQ(sem_trywait(&waitset->notify), 0);

    control.Release(waitsetId, waitsetSlot);
}

TEST_F(PopoWaitSetControlTest, UserTriggerMarksNotificationReadyAndPostsEveryTrigger)
{
    constexpr uint32_t waitsetRuntimeId = 61U;
    constexpr uint32_t triggerId = 77U;
    constexpr uint32_t attachmentIndex = 7U;

    MemoryManager memory{shmName, cfg};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();

    WaitSetControl control{memory};
    uint32_t waitsetId = INVALID_WAITSET_ID;
    uint32_t waitsetSlot = INVALID_WAITSET_SLOT;
    std::string error;
    ASSERT_TRUE(control.Allocate(waitsetRuntimeId, waitsetId, waitsetSlot, error)) << error;
    ASSERT_TRUE(control.AttachUserTrigger(waitsetId, waitsetSlot, triggerId, attachmentIndex));

    auto* waitset = control.CurrentWaitSet(waitsetId, waitsetSlot);
    ASSERT_NE(waitset, nullptr);
    EXPECT_EQ(waitset->attachmentKinds[attachmentIndex].load(std::memory_order_acquire),
              static_cast<uint8_t>(WaitSetAttachmentKind::USER_TRIGGER));
    EXPECT_EQ(waitset->attachmentIds[attachmentIndex].load(std::memory_order_acquire), triggerId);
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 0U);

    EXPECT_TRUE(control.TriggerUserNotification(waitsetId, waitsetSlot, triggerId, attachmentIndex));
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 1U);
    EXPECT_EQ(sem_trywait(&waitset->notify), 0);
    EXPECT_TRUE(control.ConsumeUserNotification(waitsetId, waitsetSlot, triggerId, attachmentIndex));
    EXPECT_EQ(waitset->activeNotifications[attachmentIndex].load(std::memory_order_acquire), 0U);
    EXPECT_FALSE(control.ConsumeUserNotification(waitsetId, waitsetSlot, triggerId, attachmentIndex));
    EXPECT_FALSE(control.ConsumeUserNotification(waitsetId, waitsetSlot, triggerId + 1U, attachmentIndex));
    EXPECT_FALSE(control.ConsumeUserNotification(waitsetId, waitsetSlot, triggerId, attachmentIndex + 1U));

    EXPECT_TRUE(control.TriggerUserNotification(waitsetId, waitsetSlot, triggerId, attachmentIndex));
    EXPECT_EQ(sem_trywait(&waitset->notify), 0);

    control.Release(waitsetId, waitsetSlot);
}

} // namespace
