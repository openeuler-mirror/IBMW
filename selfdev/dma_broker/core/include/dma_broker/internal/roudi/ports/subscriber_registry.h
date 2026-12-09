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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_SUBSCRIBER_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_SUBSCRIBER_REGISTRY_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/ports/publisher_registry.h"
#include "dma_broker/internal/roudi/ports/topic_registry.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// Subscriber registration/table helper. Data-path queue push/take lives in
// ChunkDistributor/ChunkReceiver.
class SubscriberRegistry {
public:
    explicit SubscriberRegistry(MemoryManager& memory) noexcept;

    bool RegisterSubscriberLocked(uint32_t runtimeId, const std::string& topic, TopicData& topicData, uint32_t maxHeld,
                                  TopicRegistry& topics, PublisherRegistry& publishers, uint32_t& outSubscriberId,
                                  uint32_t& outSubscriberSlot) noexcept;

    uint32_t FindSubscriberSlotLocked(uint32_t subscriberId) noexcept;
    uint32_t ActiveSubscribers() const noexcept;

private:
    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_SUBSCRIBER_REGISTRY_HPP
