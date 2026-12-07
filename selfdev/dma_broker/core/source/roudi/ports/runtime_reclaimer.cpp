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

#include "dma_broker/internal/roudi/ports/runtime_reclaimer.h"

#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"

#include <atomic>
#include <thread>
#include <vector>

namespace dma_broker {
namespace {
constexpr uint8_t KindToStorage(WaitSetAttachmentKind kind) noexcept
{
    return static_cast<uint8_t>(kind);
}
} // namespace

RuntimeReclaimer::RuntimeReclaimer(MemoryManager& memory, TopicRegistry& topics, PublisherRegistry& publishers,
                                   SubscriberRegistry& subscribers) noexcept
    : memory_(memory), topics_(topics), publishers_(publishers), subscribers_(subscribers)
{}

bool RuntimeReclaimer::UnregisterSubscriber(uint32_t runtimeId, uint32_t subscriberId, uint32_t& freedChunks) noexcept
{
    freedChunks = 0U;
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U || subscriberId == 0U) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    const uint32_t subscriberSlot = subscribers_.FindSubscriberSlotLocked(subscriberId);
    if (subscriberSlot == INVALID_SUBSCRIBER_SLOT) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }

    const auto& queue = state->popo.subscriberPorts[subscriberSlot];
    const bool ownedByRuntime = IsSubscriberPortActive(queue.lifecycle) && queue.ownerRuntimeId == runtimeId;
    pthread_mutex_unlock(&state->mutex);
    if (!ownedByRuntime) {
        return false;
    }

    freedChunks = ReclaimSubscriber(subscriberId);
    return true;
}

uint32_t RuntimeReclaimer::ReclaimSubscriber(uint32_t subscriberId, bool ownerRuntimeDead) noexcept
{
    auto* state = memory_.State();
    if (!state || subscriberId == 0U) {
        return 0U;
    }

    pthread_mutex_lock(&state->mutex);
    const uint32_t subscriberSlot = subscribers_.FindSubscriberSlotLocked(subscriberId);
    if (subscriberSlot == INVALID_SUBSCRIBER_SLOT) {
        pthread_mutex_unlock(&state->mutex);
        return 0U;
    }
    auto* queue = &state->popo.subscriberPorts[subscriberSlot];
    const uint32_t oldSubscriberId = queue->subscriberId.load(std::memory_order_acquire);
    queue->lifecycle.store(static_cast<uint32_t>(SubscriberPortLifecycle::CLOSING), std::memory_order_release);
    topics_.DetachSubscriberFromTopicsLocked(subscriberSlot);
    DetachSubscriberFromWaitSetLocked(state, *queue);
    publishers_.DetachSubscriberFromPublishersLocked(subscriberSlot, oldSubscriberId);

    if (!ownerRuntimeDead) {
        while (queue->receiverOperations.load(std::memory_order_acquire) != 0U) {
            std::this_thread::yield();
        }
    }

    ChunkReceiver receiver{memory_};
    const uint32_t freedChunks = receiver.ReclaimSubscriberChunks(*queue);

    queue->subscriberId.store(0U, std::memory_order_release);
    queue->ownerRuntimeId = INVALID_RUNTIME_ID;
    queue->topicName[0] = '\0';
    queue->waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_release);
    queue->lifecycle.store(static_cast<uint32_t>(SubscriberPortLifecycle::FREE), std::memory_order_release);
    pthread_mutex_unlock(&state->mutex);
    return freedChunks;
}

uint32_t RuntimeReclaimer::ReclaimRuntime(uint32_t runtimeId) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        return 0U;
    }

    std::vector<uint32_t> subscriberIds;
    pthread_mutex_lock(&state->mutex);
    for (const auto& queue : state->popo.subscriberPorts) {
        if (IsSubscriberPortActive(queue.lifecycle) && queue.ownerRuntimeId == runtimeId) {
            subscriberIds.push_back(queue.subscriberId.load(std::memory_order_acquire));
        }
    }
    pthread_mutex_unlock(&state->mutex);

    uint32_t freedChunks = 0U;
    for (const auto subscriberId : subscriberIds) {
        freedChunks += ReclaimSubscriber(subscriberId, true);
    }

    pthread_mutex_lock(&state->mutex);
    freedChunks += publishers_.ReclaimPublishersForRuntimeLocked(runtimeId, topics_);

    for (auto& waitset : state->popo.waitsets) {
        if (waitset.active.load(std::memory_order_acquire) != 0U && waitset.ownerRuntimeId == runtimeId) {
            ResetWaitSetLocked(state, waitset);
        }
    }
    pthread_mutex_unlock(&state->mutex);
    return freedChunks;
}

WaitSetData* RuntimeReclaimer::FindWaitSetLocked(SharedState* state, uint32_t waitsetId) noexcept
{
    if (!state || waitsetId == INVALID_WAITSET_ID) {
        return nullptr;
    }
    for (auto& waitset : state->popo.waitsets) {
        if (waitset.active.load(std::memory_order_acquire) != 0U &&
            waitset.waitsetId.load(std::memory_order_acquire) == waitsetId) {
            return &waitset;
        }
    }
    return nullptr;
}

void RuntimeReclaimer::DetachSubscriberFromWaitSetLocked(SharedState* state, SubscriberPortData& queue) noexcept
{
    WaitSetData* waitset = nullptr;
    const uint64_t bindingValue = queue.waitsetBinding.exchange(NO_WAITSET_BINDING, std::memory_order_acq_rel);
    const auto binding = UnpackWaitSetBinding(bindingValue);
    const uint32_t subscriberId = queue.subscriberId.load(std::memory_order_acquire);
    if (state && binding.waitsetSlot < MAX_WAITSETS) {
        waitset = &state->popo.waitsets[binding.waitsetSlot];
    }
    if (!waitset || waitset->active.load(std::memory_order_acquire) == 0U ||
        waitset->waitsetId.load(std::memory_order_acquire) != binding.waitsetId) {
        waitset = FindWaitSetLocked(state, binding.waitsetId);
    }
    if (waitset && binding.waitsetIndex < MAX_WAITSET_ATTACHMENTS &&
        waitset->attachmentKinds[binding.waitsetIndex].load(std::memory_order_acquire) ==
            KindToStorage(WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA) &&
        waitset->attachmentIds[binding.waitsetIndex].load(std::memory_order_acquire) == subscriberId) {
        waitset->attachmentIds[binding.waitsetIndex].store(0U, std::memory_order_release);
        waitset->attachmentKinds[binding.waitsetIndex].store(KindToStorage(WaitSetAttachmentKind::NONE),
                                                             std::memory_order_release);
        waitset->activeNotifications[binding.waitsetIndex].store(0U, std::memory_order_release);
    }
}

namespace {
void ClearSubscriberWaitSetBinding(SharedState& state, uint32_t subscriberId, uint64_t binding) noexcept
{
    for (auto& queue : state.popo.subscriberPorts) {
        if (IsSubscriberPortActive(queue.lifecycle) &&
            queue.subscriberId.load(std::memory_order_acquire) == subscriberId) {
            uint64_t observedBinding = binding;
            queue.waitsetBinding.compare_exchange_strong(observedBinding, NO_WAITSET_BINDING, std::memory_order_acq_rel,
                                                         std::memory_order_acquire);
            break;
        }
    }
}
} // namespace

void RuntimeReclaimer::ResetWaitSetLocked(SharedState* state, WaitSetData& waitset) noexcept
{
    const uint32_t waitsetId = waitset.waitsetId.load(std::memory_order_acquire);
    const uint32_t waitsetSlot = static_cast<uint32_t>(&waitset - &state->popo.waitsets[0]);
    for (uint32_t i = 0U; i < MAX_WAITSET_ATTACHMENTS; ++i) {
        const auto kind = waitset.attachmentKinds[i].load(std::memory_order_acquire);
        const uint32_t subscriberId = waitset.attachmentIds[i].load(std::memory_order_acquire);
        if (kind == KindToStorage(WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA) && subscriberId != 0U) {
            ClearSubscriberWaitSetBinding(*state, subscriberId, PackWaitSetBinding(waitsetId, waitsetSlot, i));
        }
        waitset.attachmentIds[i].store(0U, std::memory_order_release);
        waitset.attachmentKinds[i].store(KindToStorage(WaitSetAttachmentKind::NONE), std::memory_order_release);
        waitset.activeNotifications[i].store(0U, std::memory_order_release);
    }
    waitset.active.store(0U, std::memory_order_release);
    waitset.waitsetId.store(INVALID_WAITSET_ID, std::memory_order_release);
    waitset.ownerRuntimeId = INVALID_RUNTIME_ID;
    waitset.waiterCount.store(0U, std::memory_order_release);
}

} // namespace dma_broker
