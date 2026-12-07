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

#include "dma_broker/internal/popo/waitset/wait_set_notifier.h"

#include <semaphore.h>

#include <atomic>

namespace dma_broker {
namespace {
constexpr uint8_t KindToStorage(WaitSetAttachmentKind kind) noexcept
{
    return static_cast<uint8_t>(kind);
}

WaitSetData* ResolveWaitSet(MemoryManager& memory, const WaitSetBinding& binding, WaitSetAttachmentKind kind,
                            uint32_t endpointId) noexcept
{
    auto* state = memory.State();
    auto* waitset = state && binding.Valid() ? &state->popo.waitsets[binding.waitsetSlot] : nullptr;
    if (!waitset || waitset->active.load(std::memory_order_acquire) == 0U ||
        waitset->waitsetId.load(std::memory_order_acquire) != binding.waitsetId ||
        waitset->attachmentKinds[binding.waitsetIndex].load(std::memory_order_acquire) != KindToStorage(kind) ||
        waitset->attachmentIds[binding.waitsetIndex].load(std::memory_order_acquire) != endpointId) {
        return nullptr;
    }
    return waitset;
}
} // namespace

WaitSetNotifier::WaitSetNotifier(MemoryManager& memory) noexcept : memory_(memory) {}

PreparedWaitSetNotification WaitSetNotifier::PrepareNotification(SubscriberPortData& queue) noexcept
{
    const uint64_t bindingValue = queue.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    const uint32_t subscriberId = queue.subscriberId.load(std::memory_order_acquire);
    if (!ResolveWaitSet(memory_, binding, WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA, subscriberId)) {
        return PreparedWaitSetNotification{};
    }
    return PreparedWaitSetNotification{bindingValue, MemoryManager::NowNs()};
}

void WaitSetNotifier::PostPrepared(SubscriberPortData& queue, const PreparedWaitSetNotification& prepared) noexcept
{
    (void)prepared;

    // Resolve the binding again after the queue entry has been published. An
    // attachment may be installed between prepareNotification() and push().
    // In that case attachSubscriber() either observes the queued entry itself,
    // or this path observes the newly installed binding and posts the wakeup.
    const uint64_t bindingValue = queue.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    const uint32_t subscriberId = queue.subscriberId.load(std::memory_order_acquire);
    auto* waitset = ResolveWaitSet(memory_, binding, WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA, subscriberId);
    if (!waitset) {
        return;
    }

    const uint8_t wasActive =
        waitset->activeNotifications[binding.waitsetIndex].exchange(1U, std::memory_order_acq_rel);
    if (wasActive == 0U) {
        sem_post(&waitset->notify);
    }
}

void WaitSetNotifier::ResetIfQueueDrained(SubscriberPortData& queue) noexcept
{
    if (!queue.chunkQueue.Empty()) {
        return;
    }

    const uint64_t bindingValue = queue.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    const uint32_t subscriberId = queue.subscriberId.load(std::memory_order_acquire);
    auto* waitset = ResolveWaitSet(memory_, binding, WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA, subscriberId);
    if (!waitset) {
        return;
    }

    auto& active = waitset->activeNotifications[binding.waitsetIndex];
    active.store(0U, std::memory_order_release);

    // A producer may publish between the first empty check and the clear.
    // Re-checking closes that window without serializing queue push/pop.
    if (!queue.chunkQueue.Empty() && queue.waitsetBinding.load(std::memory_order_acquire) == bindingValue &&
        active.exchange(1U, std::memory_order_acq_rel) == 0U) {
        sem_post(&waitset->notify);
    }
}

PreparedWaitSetNotification WaitSetNotifier::PrepareNotification(RpcReceiverData& receiver, WaitSetAttachmentKind kind,
                                                                 uint32_t endpointId) noexcept
{
    const uint64_t bindingValue = receiver.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    if (!ResolveWaitSet(memory_, binding, kind, endpointId)) {
        return PreparedWaitSetNotification{};
    }
    return PreparedWaitSetNotification{bindingValue, MemoryManager::NowNs()};
}

void WaitSetNotifier::PostPrepared(RpcReceiverData& receiver, WaitSetAttachmentKind kind, uint32_t endpointId,
                                   const PreparedWaitSetNotification& prepared) noexcept
{
    (void)prepared;
    const uint64_t bindingValue = receiver.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    auto* waitset = ResolveWaitSet(memory_, binding, kind, endpointId);
    if (!waitset) {
        return;
    }
    const uint8_t wasActive =
        waitset->activeNotifications[binding.waitsetIndex].exchange(1U, std::memory_order_acq_rel);
    if (wasActive == 0U) {
        sem_post(&waitset->notify);
    }
}

void WaitSetNotifier::ResetIfQueueDrained(RpcReceiverData& receiver, WaitSetAttachmentKind kind,
                                          uint32_t endpointId) noexcept
{
    if (!receiver.chunkQueue.Empty()) {
        return;
    }
    const uint64_t bindingValue = receiver.waitsetBinding.load(std::memory_order_acquire);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    auto* waitset = ResolveWaitSet(memory_, binding, kind, endpointId);
    if (!waitset) {
        return;
    }
    auto& active = waitset->activeNotifications[binding.waitsetIndex];
    active.store(0U, std::memory_order_release);
    if (!receiver.chunkQueue.Empty() && receiver.waitsetBinding.load(std::memory_order_acquire) == bindingValue &&
        active.exchange(1U, std::memory_order_acq_rel) == 0U) {
        sem_post(&waitset->notify);
    }
}

} // namespace dma_broker
