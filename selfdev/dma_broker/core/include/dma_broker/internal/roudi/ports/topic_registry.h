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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_TOPIC_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_TOPIC_REGISTRY_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/topic_data.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// Topic table helper. Callers hold SharedState::mutex for mutating methods.
class TopicRegistry {
public:
    explicit TopicRegistry(MemoryManager& memory) noexcept;

    bool TopicExists(const std::string& topic) const noexcept;
    TopicData* FindTopicLocked(const std::string& topic) noexcept;
    TopicData* FindOrCreateTopicLocked(const std::string& topic) noexcept;
    TopicData* FindTopicByIdLocked(uint32_t topicId) noexcept;
    void AttachPublisherLocked(TopicData& topic) noexcept;
    void DetachPublisherLocked(uint32_t topicId) noexcept;
    bool AttachSubscriberLocked(TopicData& topic, uint32_t subscriberSlot) noexcept;
    void DetachSubscriberFromTopicsLocked(uint32_t subscriberSlot) noexcept;
    void RemoveIfUnusedLocked(TopicData& topic) noexcept;

private:
    void ResetDynamicTopicLocked(TopicData& topic) noexcept;
    static bool TopicNameEquals(const char* lhs, const std::string& rhs) noexcept;

    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_TOPIC_REGISTRY_HPP
