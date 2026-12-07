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

#include "dma_broker/internal/roudi/ports/topic_registry.h"

#include <cstring>

namespace dma_broker {

TopicRegistry::TopicRegistry(MemoryManager& memory) noexcept : memory_(memory) {}

bool TopicRegistry::TopicExists(const std::string& topic) const noexcept
{
    const auto* state = memory_.State();
    if (!state) {
        return false;
    }
    for (uint32_t i = 0U; i < MAX_TOPICS; ++i) {
        if (state->popo.topics[i].active && TopicNameEquals(state->popo.topics[i].name, topic)) {
            return true;
        }
    }
    return false;
}

TopicData* TopicRegistry::FindTopicLocked(const std::string& topic) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return nullptr;
    }
    for (uint32_t i = 0U; i < MAX_TOPICS; ++i) {
        if (state->popo.topics[i].active && TopicNameEquals(state->popo.topics[i].name, topic)) {
            return &state->popo.topics[i];
        }
    }
    return nullptr;
}

TopicData* TopicRegistry::FindOrCreateTopicLocked(const std::string& topic) noexcept
{
    auto* state = memory_.State();
    if (!state || topic.empty() || topic.size() >= TOPIC_NAME_LENGTH) {
        return nullptr;
    }
    if (auto* existing = FindTopicLocked(topic)) {
        return existing;
    }
    if (state->mepoo.generalPoolCount == 0U || state->popo.nTopics >= MAX_TOPICS) {
        return nullptr;
    }

    for (auto& candidate : state->popo.topics) {
        if (candidate.active != 0U) {
            continue;
        }
        candidate.active = 1U;
        candidate.configured = 0U;
        candidate.topicId = state->popo.nextTopicId++;
        if (candidate.topicId == 0U) {
            candidate.topicId = state->popo.nextTopicId++;
        }
        candidate.allocationKind = PayloadPoolKind::GENERAL;
        candidate.specializedPoolId = INVALID_POOL_ID;
        candidate.publisherCount = 0U;
        candidate.subscriberCount = 0U;
        for (auto& slot : candidate.subscriberSlots) {
            slot = INVALID_SUBSCRIBER_SLOT;
        }
        MemoryManager::CopyString(candidate.name, TOPIC_NAME_LENGTH, topic);
        candidate.publisherName[0] = '\0';
        ++state->popo.nTopics;
        return &candidate;
    }
    return nullptr;
}

TopicData* TopicRegistry::FindTopicByIdLocked(uint32_t topicId) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return nullptr;
    }
    for (uint32_t i = 0U; i < MAX_TOPICS; ++i) {
        if (state->popo.topics[i].active && state->popo.topics[i].topicId == topicId) {
            return &state->popo.topics[i];
        }
    }
    return nullptr;
}

void TopicRegistry::AttachPublisherLocked(TopicData& topic) noexcept
{
    if (topic.active != 0U) {
        ++topic.publisherCount;
    }
}

void TopicRegistry::DetachPublisherLocked(uint32_t topicId) noexcept
{
    auto* topic = FindTopicByIdLocked(topicId);
    if (!topic) {
        return;
    }
    if (topic->publisherCount > 0U) {
        --topic->publisherCount;
    }
    if (topic->publisherCount == 0U) {
        topic->publisherName[0] = '\0';
    }
    RemoveIfUnusedLocked(*topic);
}

bool TopicRegistry::AttachSubscriberLocked(TopicData& topic, uint32_t subscriberSlot) noexcept
{
    if (subscriberSlot >= MAX_SUBSCRIBERS) {
        return false;
    }
    for (uint32_t i = 0U; i < topic.subscriberCount; ++i) {
        if (topic.subscriberSlots[i] == subscriberSlot) {
            return true;
        }
    }
    if (topic.subscriberCount >= MAX_SUBSCRIBERS_PER_TOPIC) {
        return false;
    }
    topic.subscriberSlots[topic.subscriberCount] = subscriberSlot;
    ++topic.subscriberCount;
    return true;
}

void TopicRegistry::DetachSubscriberFromTopicsLocked(uint32_t subscriberSlot) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return;
    }
    for (uint32_t topicIndex = 0U; topicIndex < MAX_TOPICS; ++topicIndex) {
        auto& topic = state->popo.topics[topicIndex];
        if (topic.active == 0U) {
            continue;
        }
        for (uint32_t i = 0U; i < topic.subscriberCount; ++i) {
            if (topic.subscriberSlots[i] == subscriberSlot) {
                topic.subscriberSlots[i] = topic.subscriberSlots[topic.subscriberCount - 1U];
                --topic.subscriberCount;
                topic.subscriberSlots[topic.subscriberCount] = INVALID_SUBSCRIBER_SLOT;
                RemoveIfUnusedLocked(topic);
                break;
            }
        }
    }
}

void TopicRegistry::RemoveIfUnusedLocked(TopicData& topic) noexcept
{
    if (topic.active != 0U && topic.configured == 0U && topic.publisherCount == 0U && topic.subscriberCount == 0U) {
        ResetDynamicTopicLocked(topic);
    }
}

void TopicRegistry::ResetDynamicTopicLocked(TopicData& topic) noexcept
{
    auto* state = memory_.State();
    if (!state || topic.configured != 0U) {
        return;
    }
    topic.active = 0U;
    topic.topicId = 0U;
    topic.allocationKind = PayloadPoolKind::GENERAL;
    topic.specializedPoolId = INVALID_POOL_ID;
    topic.publisherCount = 0U;
    topic.subscriberCount = 0U;
    for (auto& slot : topic.subscriberSlots) {
        slot = INVALID_SUBSCRIBER_SLOT;
    }
    topic.name[0] = '\0';
    topic.publisherName[0] = '\0';
    if (state->popo.nTopics > 0U) {
        --state->popo.nTopics;
    }
}

bool TopicRegistry::TopicNameEquals(const char* lhs, const std::string& rhs) noexcept
{
    return std::strncmp(lhs, rhs.c_str(), TOPIC_NAME_LENGTH) == 0;
}

} // namespace dma_broker
