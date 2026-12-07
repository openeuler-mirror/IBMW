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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PORT_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PORT_REGISTRY_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/ports/publisher_registry.h"
#include "dma_broker/internal/roudi/ports/runtime_reclaimer.h"
#include "dma_broker/internal/roudi/ports/service_registry.h"
#include "dma_broker/internal/roudi/ports/subscriber_registry.h"
#include "dma_broker/internal/roudi/ports/topic_registry.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// RouDi-side pub/sub registry and matching facade. It owns the topic lookup,
// subscriber queue registration, fan-out matching, and subscriber reclaim
// logic; it deliberately does not own chunk storage.
class PortRegistry {
public:
    explicit PortRegistry(MemoryManager& memory) noexcept;

    bool RegisterPublisher(uint32_t runtimeId, const std::string& topic, const std::string& publisherName,
                           uint32_t& outPublisherId, uint32_t& outPublisherSlot, uint32_t& outTopicId,
                           PayloadPoolKind& outAllocationKind, uint32_t& outMaxPayloadSize) noexcept;
    bool RegisterSubscriber(uint32_t runtimeId, const std::string& topic, uint32_t& outSubscriberId,
                            uint32_t& outSubscriberSlot, uint32_t* outTopicId = nullptr) noexcept;
    bool UnregisterPublisher(uint32_t runtimeId, uint32_t publisherId, uint32_t& freedChunks) noexcept;
    bool UnregisterSubscriber(uint32_t runtimeId, uint32_t subscriberId, uint32_t& freedChunks) noexcept;
    bool RegisterClient(const ClientRegistrationRequest& request, uint32_t domainId, uint32_t& outClientId,
                        uint32_t& outClientSlot, uint32_t& outServiceId,
                        uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool RegisterServer(const ServerRegistrationRequest& request, uint32_t domainId, uint32_t& outServerId,
                        uint32_t& outServerSlot, uint32_t& outServiceId,
                        uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool UnregisterClient(uint32_t runtimeId, uint32_t clientId, uint32_t& freedChunks) noexcept;
    bool UnregisterServer(uint32_t runtimeId, uint32_t serverId, uint32_t& freedChunks) noexcept;

    bool TopicExists(const std::string& topic) const noexcept;
    uint32_t ReclaimSubscriber(uint32_t subscriberId) noexcept;
    uint32_t ReclaimRuntime(uint32_t runtimeId) noexcept;
    uint32_t ActivePublishers() const noexcept;
    uint32_t ActiveSubscribers() const noexcept;
    uint32_t ActiveClients() const noexcept;
    uint32_t ActiveServers() const noexcept;

private:
    MemoryManager& memory_;
    TopicRegistry topics_;
    PublisherRegistry publishers_;
    SubscriberRegistry subscribers_;
    ServiceRegistry services_;
    RuntimeReclaimer reclaimer_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_PORT_REGISTRY_HPP
