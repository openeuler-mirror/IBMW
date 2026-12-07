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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PUBLISHER_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PUBLISHER_REGISTRY_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/ports/topic_registry.h"
#include "dma_broker/internal/popo/ports/publisher_port_data.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// Publisher table + pre-matched distributor cache helper.
class PublisherRegistry {
public:
    explicit PublisherRegistry(MemoryManager& memory) noexcept;

    bool RegisterPublisherLocked(uint32_t runtimeId, TopicData& topicData, const std::string& topic,
                                 const std::string& publisherName, uint32_t& outPublisherId, uint32_t& outPublisherSlot,
                                 uint32_t& outTopicId, PayloadPoolKind& outAllocationKind,
                                 uint32_t& outMaxPayloadSize) noexcept;

    void AttachSubscriberToPublishersLocked(uint32_t topicId, uint32_t subscriberSlot, uint32_t subscriberId,
                                            uint32_t subscriberGeneration) noexcept;
    void DetachSubscriberFromPublishersLocked(uint32_t subscriberSlot, uint32_t subscriberId) noexcept;
    bool UnregisterPublisherLocked(uint32_t runtimeId, uint32_t publisherId, TopicRegistry& topics,
                                   uint32_t& freedChunks) noexcept;
    uint32_t ReclaimPublishersForRuntimeLocked(uint32_t runtimeId, TopicRegistry& topics) noexcept;

    uint32_t ActivePublishers() const noexcept;

private:
    static void ClearSubscriberCacheLocked(PublisherPortData& publisher) noexcept;
    static void ResetPublisherLocked(PublisherPortData& publisher) noexcept;

    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PUBLISHER_REGISTRY_HPP
