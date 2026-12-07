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

#include "dma_broker/internal/roudi/ports/subscriber_registry.h"

#include <atomic>

namespace dma_broker {

SubscriberRegistry::SubscriberRegistry(MemoryManager& memory) noexcept : memory_(memory) {}

bool SubscriberRegistry::RegisterSubscriberLocked(uint32_t runtimeId, const std::string& topic, TopicData& topicData,
                                                  uint32_t maxHeld, TopicRegistry& topics,
                                                  PublisherRegistry& publishers, uint32_t& outSubscriberId,
                                                  uint32_t& outSubscriberSlot) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        return false;
    }

    for (uint32_t slot = 0U; slot < MAX_SUBSCRIBERS; ++slot) {
        auto& queue = state->popo.subscriberPorts[slot];
        if (queue.lifecycle.load(std::memory_order_acquire) == static_cast<uint32_t>(SubscriberPortLifecycle::FREE)) {
            if (!topics.AttachSubscriberLocked(topicData, slot)) {
                return false;
            }

            const uint32_t newSubscriberId = state->popo.nextSubscriberId++;
            uint32_t newGeneration = queue.generation.load(std::memory_order_relaxed) + 1U;
            if (newGeneration == 0U) {
                newGeneration = 1U;
            }
            queue.subscriberId.store(newSubscriberId, std::memory_order_release);
            queue.generation.store(newGeneration, std::memory_order_release);
            queue.ownerRuntimeId = runtimeId;
            queue.chunkQueue.Reset();
            queue.usedChunks.Reset(maxHeld);
            queue.maxHeld = maxHeld;
            queue.queueCapacity = SUBSCRIBER_QUEUE_CAPACITY;
            queue.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_release);
            queue.receiverOperations.store(0U, std::memory_order_relaxed);
            queue.userHeld.store(0U, std::memory_order_relaxed);
            queue.overlimitTakeDrops.store(0U, std::memory_order_relaxed);
            MemoryManager::CopyString(queue.topicName, TOPIC_NAME_LENGTH, topic);
            outSubscriberId = newSubscriberId;
            outSubscriberSlot = slot;
            queue.lifecycle.store(static_cast<uint32_t>(SubscriberPortLifecycle::ACTIVE), std::memory_order_release);
            publishers.AttachSubscriberToPublishersLocked(topicData.topicId, slot, newSubscriberId, newGeneration);
            return true;
        }
    }
    return false;
}

uint32_t SubscriberRegistry::FindSubscriberSlotLocked(uint32_t subscriberId) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return INVALID_SUBSCRIBER_SLOT;
    }
    for (uint32_t slot = 0U; slot < MAX_SUBSCRIBERS; ++slot) {
        auto& queue = state->popo.subscriberPorts[slot];
        if (IsSubscriberPortActive(queue.lifecycle) &&
            queue.subscriberId.load(std::memory_order_acquire) == subscriberId) {
            return slot;
        }
    }
    return INVALID_SUBSCRIBER_SLOT;
}

uint32_t SubscriberRegistry::ActiveSubscribers() const noexcept
{
    const auto* state = memory_.State();
    if (!state) {
        return 0U;
    }
    uint32_t count = 0U;
    for (const auto& queue : state->popo.subscriberPorts) {
        if (IsSubscriberPortActive(queue.lifecycle)) {
            ++count;
        }
    }
    return count;
}

} // namespace dma_broker
