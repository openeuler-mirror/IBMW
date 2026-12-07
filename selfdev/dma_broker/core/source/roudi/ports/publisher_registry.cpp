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

#include "dma_broker/internal/roudi/ports/publisher_registry.h"

#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"
#include "dma_broker/internal/sync/process_shared_mutex.h"

namespace dma_broker {

PublisherRegistry::PublisherRegistry(MemoryManager& memory) noexcept : memory_(memory) {}

namespace {
bool CanRegisterPublisher(const SharedState& state, const TopicData& topicData, uint32_t runtimeId) noexcept
{
    const bool validSpecialized =
        topicData.allocationKind != PayloadPoolKind::SPECIALIZED ||
        (topicData.specializedPoolId < state.mepoo.nPools &&
         state.mepoo.payloadPoolStates[topicData.specializedPoolId].kind == PayloadPoolKind::SPECIALIZED);
    const bool validGeneral = topicData.allocationKind != PayloadPoolKind::GENERAL || state.mepoo.generalPoolCount > 0U;
    return topicData.active != 0U && validSpecialized && validGeneral && runtimeId != INVALID_RUNTIME_ID &&
           runtimeId != 0U;
}

uint32_t MaxPublisherPayloadSize(const SharedState& state, const TopicData& topicData) noexcept
{
    if (topicData.allocationKind == PayloadPoolKind::SPECIALIZED) {
        return state.mepoo.payloadPoolStates[topicData.specializedPoolId].payloadCapacity;
    }
    const uint32_t largestPoolId = state.mepoo.generalPoolIds[state.mepoo.generalPoolCount - 1U];
    return state.mepoo.payloadPoolStates[largestPoolId].payloadCapacity;
}

void PopulateSubscriberCacheLocked(PublisherPortData& publisher, const SharedState& state,
                                   const TopicData& topicData) noexcept
{
    for (uint32_t i = 0U; i < topicData.subscriberCount && publisher.subscriberCount < MAX_SUBSCRIBERS_PER_PUBLISHER;
         ++i) {
        const uint32_t slot = topicData.subscriberSlots[i];
        if (slot == INVALID_SUBSCRIBER_SLOT || slot >= MAX_SUBSCRIBERS) {
            continue;
        }
        const auto& queue = state.popo.subscriberPorts[slot];
        if (IsSubscriberPortActive(queue.lifecycle)) {
            const uint32_t subscriberId = queue.subscriberId.load(std::memory_order_acquire);
            const uint32_t subscriberGeneration = queue.generation.load(std::memory_order_acquire);
            if (subscriberId == 0U) {
                continue;
            }
            const uint32_t cacheIndex = publisher.subscriberCount++;
            publisher.subscriberSlots[cacheIndex] = slot;
            publisher.subscriberIds[cacheIndex] = subscriberId;
            publisher.subscriberGenerations[cacheIndex] = subscriberGeneration;
        }
    }
}
} // namespace

bool PublisherRegistry::RegisterPublisherLocked(uint32_t runtimeId, TopicData& topicData, const std::string& topic,
                                                const std::string& publisherName, uint32_t& outPublisherId,
                                                uint32_t& outPublisherSlot, uint32_t& outTopicId,
                                                PayloadPoolKind& outAllocationKind,
                                                uint32_t& outMaxPayloadSize) noexcept
{
    auto* state = memory_.State();
    if (!state || !CanRegisterPublisher(*state, topicData, runtimeId)) {
        return false;
    }
    PublisherPortData* publisher = nullptr;
    uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
    for (uint32_t slot = 0U; slot < MAX_PUBLISHERS; ++slot) {
        auto& port = state->popo.publisherPorts[slot];
        if (!port.active) {
            publisher = &port;
            publisherSlot = slot;
            break;
        }
    }
    if (!publisher) {
        return false;
    }

    LockProcessSharedMutex(publisher->mutex);
    publisher->active = 1U;
    publisher->publisherId = state->popo.nextPublisherId++;
    publisher->ownerRuntimeId = runtimeId;
    publisher->topicId = topicData.topicId;
    publisher->allocationKind = topicData.allocationKind;
    publisher->specializedPoolId = topicData.specializedPoolId;
    ClearSubscriberCacheLocked(*publisher);
    ChunkSender::ClearPublisherLoansLocked(*publisher);
    PopulateSubscriberCacheLocked(*publisher, *state, topicData);
    MemoryManager::CopyString(publisher->topicName, TOPIC_NAME_LENGTH, topic);
    MemoryManager::CopyString(publisher->publisherName, PROCESS_NAME_LENGTH, publisherName);
    UnlockProcessSharedMutex(publisher->mutex);

    MemoryManager::CopyString(topicData.publisherName, PROCESS_NAME_LENGTH, publisherName);
    ++topicData.publisherCount;
    outPublisherId = publisher->publisherId;
    outPublisherSlot = publisherSlot;
    outTopicId = topicData.topicId;
    outAllocationKind = topicData.allocationKind;
    outMaxPayloadSize = MaxPublisherPayloadSize(*state, topicData);
    return true;
}

void PublisherRegistry::AttachSubscriberToPublishersLocked(uint32_t topicId, uint32_t subscriberSlot,
                                                           uint32_t subscriberId,
                                                           uint32_t subscriberGeneration) noexcept
{
    auto* state = memory_.State();
    if (!state || subscriberSlot >= MAX_SUBSCRIBERS || subscriberId == 0U || subscriberGeneration == 0U) {
        return;
    }

    for (auto& publisher : state->popo.publisherPorts) {
        if (!publisher.active || publisher.topicId != topicId) {
            continue;
        }
        LockProcessSharedMutex(publisher.mutex);
        if (!publisher.active || publisher.topicId != topicId) {
            UnlockProcessSharedMutex(publisher.mutex);
            continue;
        }
        bool alreadyAttached = false;
        for (uint32_t i = 0U; i < publisher.subscriberCount; ++i) {
            if (publisher.subscriberSlots[i] == subscriberSlot && publisher.subscriberIds[i] == subscriberId &&
                publisher.subscriberGenerations[i] == subscriberGeneration) {
                alreadyAttached = true;
                break;
            }
        }
        if (alreadyAttached || publisher.subscriberCount >= MAX_SUBSCRIBERS_PER_PUBLISHER) {
            UnlockProcessSharedMutex(publisher.mutex);
            continue;
        }
        const uint32_t index = publisher.subscriberCount++;
        publisher.subscriberSlots[index] = subscriberSlot;
        publisher.subscriberIds[index] = subscriberId;
        publisher.subscriberGenerations[index] = subscriberGeneration;
        UnlockProcessSharedMutex(publisher.mutex);
    }
}

void PublisherRegistry::DetachSubscriberFromPublishersLocked(uint32_t subscriberSlot, uint32_t subscriberId) noexcept
{
    auto* state = memory_.State();
    if (!state || subscriberSlot >= MAX_SUBSCRIBERS || subscriberId == 0U) {
        return;
    }

    for (auto& publisher : state->popo.publisherPorts) {
        if (!publisher.active) {
            continue;
        }
        LockProcessSharedMutex(publisher.mutex);
        if (!publisher.active) {
            UnlockProcessSharedMutex(publisher.mutex);
            continue;
        }
        for (uint32_t i = 0U; i < publisher.subscriberCount; ++i) {
            if (publisher.subscriberSlots[i] != subscriberSlot || publisher.subscriberIds[i] != subscriberId) {
                continue;
            }
            const uint32_t last = publisher.subscriberCount - 1U;
            publisher.subscriberSlots[i] = publisher.subscriberSlots[last];
            publisher.subscriberIds[i] = publisher.subscriberIds[last];
            publisher.subscriberGenerations[i] = publisher.subscriberGenerations[last];
            publisher.subscriberSlots[last] = INVALID_SUBSCRIBER_SLOT;
            publisher.subscriberIds[last] = 0U;
            publisher.subscriberGenerations[last] = 0U;
            --publisher.subscriberCount;
            break;
        }
        UnlockProcessSharedMutex(publisher.mutex);
    }
}

bool PublisherRegistry::UnregisterPublisherLocked(uint32_t runtimeId, uint32_t publisherId, TopicRegistry& topics,
                                                  uint32_t& freedChunks) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U || publisherId == INVALID_PUBLISHER_ID ||
        publisherId == 0U) {
        return false;
    }

    ChunkSender sender{memory_};
    for (auto& publisher : state->popo.publisherPorts) {
        if (!publisher.active || publisher.ownerRuntimeId != runtimeId || publisher.publisherId != publisherId) {
            continue;
        }

        const uint32_t topicId = publisher.topicId;
        LockProcessSharedMutex(publisher.mutex);
        freedChunks += sender.ReclaimPublisherLoansLocked(publisher, runtimeId);
        ResetPublisherLocked(publisher);
        UnlockProcessSharedMutex(publisher.mutex);

        topics.DetachPublisherLocked(topicId);
        return true;
    }
    return false;
}

uint32_t PublisherRegistry::ReclaimPublishersForRuntimeLocked(uint32_t runtimeId, TopicRegistry& topics) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return 0U;
    }

    uint32_t freedChunks = 0U;
    ChunkSender sender{memory_};
    for (auto& publisher : state->popo.publisherPorts) {
        if (!publisher.active || publisher.ownerRuntimeId != runtimeId) {
            continue;
        }

        const uint32_t topicId = publisher.topicId;
        LockProcessSharedMutex(publisher.mutex);
        freedChunks += sender.ReclaimPublisherLoansLocked(publisher, runtimeId);
        ResetPublisherLocked(publisher);
        UnlockProcessSharedMutex(publisher.mutex);

        topics.DetachPublisherLocked(topicId);
    }
    freedChunks += sender.ReclaimOrphanPublisherLoans(runtimeId);
    return freedChunks;
}

uint32_t PublisherRegistry::ActivePublishers() const noexcept
{
    const auto* state = memory_.State();
    if (!state) {
        return 0U;
    }
    uint32_t count = 0U;
    for (const auto& publisher : state->popo.publisherPorts) {
        if (publisher.active) {
            ++count;
        }
    }
    return count;
}

void PublisherRegistry::ClearSubscriberCacheLocked(PublisherPortData& publisher) noexcept
{
    publisher.subscriberCount = 0U;
    for (uint32_t i = 0U; i < MAX_SUBSCRIBERS_PER_PUBLISHER; ++i) {
        publisher.subscriberSlots[i] = INVALID_SUBSCRIBER_SLOT;
        publisher.subscriberIds[i] = 0U;
        publisher.subscriberGenerations[i] = 0U;
    }
}

void PublisherRegistry::ResetPublisherLocked(PublisherPortData& publisher) noexcept
{
    publisher.active = 0U;
    publisher.publisherId = 0U;
    publisher.ownerRuntimeId = INVALID_RUNTIME_ID;
    publisher.topicId = 0U;
    publisher.allocationKind = PayloadPoolKind::GENERAL;
    publisher.specializedPoolId = INVALID_POOL_ID;
    ClearSubscriberCacheLocked(publisher);
    ChunkSender::ClearPublisherLoansLocked(publisher);
    publisher.topicName[0] = '\0';
    publisher.publisherName[0] = '\0';
}

} // namespace dma_broker
