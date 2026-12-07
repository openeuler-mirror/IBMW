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

#include "dma_broker/internal/roudi/ports/port_registry.h"

namespace dma_broker {

PortRegistry::PortRegistry(MemoryManager& memory) noexcept
    : memory_(memory),
      topics_(memory),
      publishers_(memory),
      subscribers_(memory),
      services_(memory),
      reclaimer_(memory, topics_, publishers_, subscribers_)
{}

bool PortRegistry::RegisterPublisher(uint32_t runtimeId, const std::string& topic, const std::string& publisherName,
                                     uint32_t& outPublisherId, uint32_t& outPublisherSlot, uint32_t& outTopicId,
                                     PayloadPoolKind& outAllocationKind, uint32_t& outMaxPayloadSize) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    auto* topicData = topics_.FindOrCreateTopicLocked(topic);
    const bool registered = topicData && publishers_.RegisterPublisherLocked(
                                             runtimeId, *topicData, topic, publisherName, outPublisherId,
                                             outPublisherSlot, outTopicId, outAllocationKind, outMaxPayloadSize);
    if (!registered && topicData) {
        topics_.RemoveIfUnusedLocked(*topicData);
    }
    pthread_mutex_unlock(&state->mutex);
    return registered;
}

bool PortRegistry::RegisterSubscriber(uint32_t runtimeId, const std::string& topic, uint32_t& outSubscriberId,
                                      uint32_t& outSubscriberSlot, uint32_t* outTopicId) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    auto* topicData = topics_.FindOrCreateTopicLocked(topic);
    if (!topicData || runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        if (topicData) {
            topics_.RemoveIfUnusedLocked(*topicData);
        }
        pthread_mutex_unlock(&state->mutex);
        return false;
    }
    const bool registered =
        subscribers_.RegisterSubscriberLocked(runtimeId, topic, *topicData, state->popo.defaultMaxHeldPerSubscriber,
                                              topics_, publishers_, outSubscriberId, outSubscriberSlot);
    if (registered && outTopicId) {
        *outTopicId = topicData->topicId;
    }
    if (!registered) {
        topics_.RemoveIfUnusedLocked(*topicData);
    }
    pthread_mutex_unlock(&state->mutex);
    return registered;
}

bool PortRegistry::UnregisterPublisher(uint32_t runtimeId, uint32_t publisherId, uint32_t& freedChunks) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    const bool unregistered = publishers_.UnregisterPublisherLocked(runtimeId, publisherId, topics_, freedChunks);
    pthread_mutex_unlock(&state->mutex);
    return unregistered;
}

bool PortRegistry::UnregisterSubscriber(uint32_t runtimeId, uint32_t subscriberId, uint32_t& freedChunks) noexcept
{
    return reclaimer_.UnregisterSubscriber(runtimeId, subscriberId, freedChunks);
}

bool PortRegistry::RegisterClient(const ClientRegistrationRequest& request, uint32_t domainId, uint32_t& outClientId,
                                  uint32_t& outClientSlot, uint32_t& outServiceId,
                                  uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (memory_.KernelManaged()) {
        return false;
    }
    auto* state = memory_.State();
    if (!state) {
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    const bool result =
        services_.RegisterClientLocked(request, domainId, outClientId, outClientSlot, outServiceId, outGid);
    pthread_mutex_unlock(&state->mutex);
    return result;
}

bool PortRegistry::RegisterServer(const ServerRegistrationRequest& request, uint32_t domainId, uint32_t& outServerId,
                                  uint32_t& outServerSlot, uint32_t& outServiceId,
                                  uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (memory_.KernelManaged()) {
        return false;
    }
    auto* state = memory_.State();
    if (!state) {
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    const bool result =
        services_.RegisterServerLocked(request, domainId, outServerId, outServerSlot, outServiceId, outGid);
    pthread_mutex_unlock(&state->mutex);
    return result;
}

bool PortRegistry::UnregisterClient(uint32_t runtimeId, uint32_t clientId, uint32_t& freedChunks) noexcept
{
    return services_.UnregisterClient(runtimeId, clientId, freedChunks);
}

bool PortRegistry::UnregisterServer(uint32_t runtimeId, uint32_t serverId, uint32_t& freedChunks) noexcept
{
    return services_.UnregisterServer(runtimeId, serverId, freedChunks);
}

bool PortRegistry::TopicExists(const std::string& topic) const noexcept
{
    return topics_.TopicExists(topic);
}

uint32_t PortRegistry::ReclaimSubscriber(uint32_t subscriberId) noexcept
{
    return reclaimer_.ReclaimSubscriber(subscriberId);
}

uint32_t PortRegistry::ReclaimRuntime(uint32_t runtimeId) noexcept
{
    return services_.ReclaimRuntime(runtimeId) + reclaimer_.ReclaimRuntime(runtimeId);
}

uint32_t PortRegistry::ActiveClients() const noexcept
{
    return services_.ActiveClients();
}

uint32_t PortRegistry::ActiveServers() const noexcept
{
    return services_.ActiveServers();
}

uint32_t PortRegistry::ActivePublishers() const noexcept
{
    return publishers_.ActivePublishers();
}

uint32_t PortRegistry::ActiveSubscribers() const noexcept
{
    return subscribers_.ActiveSubscribers();
}

} // namespace dma_broker
