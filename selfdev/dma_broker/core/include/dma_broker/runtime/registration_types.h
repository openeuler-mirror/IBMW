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

#ifndef DMA_BROKER_RUNTIME_REGISTRATION_TYPES_HPP
#define DMA_BROKER_RUNTIME_REGISTRATION_TYPES_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

namespace dma_broker {

enum class InterfaceSource : uint16_t {
    INTERNAL = 0U,
    RMW_DMA = 1U,
    DMA_DATA_MANAGER = 2U,
};

struct ServiceDescription {
    char service[ROS_TYPE_NAME_LENGTH]{};
    char instance[TOPIC_NAME_LENGTH]{};
    char event[EVENT_NAME_LENGTH]{};
    uint32_t classHash[4]{};
    uint16_t interfaceSource{static_cast<uint16_t>(InterfaceSource::INTERNAL)};
};

struct PublisherOptions {
    uint64_t historyCapacity{0U};
    uint8_t offerOnCreate{1U};
    uint8_t reserved[7]{};
};

struct SubscriberOptions {
    uint64_t queueCapacity{SUBSCRIBER_QUEUE_CAPACITY};
    uint8_t subscribeOnCreate{1U};
    uint8_t reserved[7]{};
};

struct ClientOptions {
    uint64_t responseQueueCapacity{RPC_QUEUE_CAPACITY};
    uint8_t connectOnCreate{1U};
    uint8_t reserved[7]{};
};

struct ServerOptions {
    uint64_t requestQueueCapacity{RPC_QUEUE_CAPACITY};
    uint8_t offerOnCreate{1U};
    uint8_t reserved[7]{};
};

struct Duration {
    uint64_t sec{0U};
    uint64_t nsec{0U};
};

struct QosProfile {
    uint8_t history{0U};
    uint8_t reliability{0U};
    uint8_t durability{0U};
    uint8_t liveliness{0U};
    uint8_t avoidRosNamespaceConventions{0U};
    uint8_t reserved[3]{};
    uint64_t depth{0U};
    Duration deadline{};
    Duration lifespan{};
    Duration livelinessLeaseDuration{};
};

struct NodeRegistrationRequest {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t domainId{0U};
    uint64_t deviceIdentifier{0U};
    char nodeName[ROS_NODE_NAME_LENGTH]{};
    char nodeNamespace[ROS_NAMESPACE_LENGTH]{};
};

struct PublisherRegistrationRequest {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    ServiceDescription service{};
    PublisherOptions options{};
    QosProfile qos{};
};

struct SubscriberRegistrationRequest {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    ServiceDescription service{};
    SubscriberOptions options{};
    QosProfile qos{};
};

struct ClientRegistrationRequest {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    ServiceDescription service{};
    ClientOptions options{};
};

struct ServerRegistrationRequest {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    ServiceDescription service{};
    ServerOptions options{};
};

struct NodeRegistrationResponse {
    int32_t status{0};
    uint32_t nodeId{INVALID_NODE_ID};
};

struct PublisherRegistrationResponse {
    int32_t status{0};
    uint32_t publisherId{INVALID_PUBLISHER_ID};
    uint32_t publisherSlot{INVALID_PUBLISHER_SLOT};
    uint32_t topicId{0U};
    uint32_t allocationKind{0U};
    uint32_t maxPayloadSize{0U};
    uint32_t poolId{INVALID_POOL_ID};
    uint32_t payloadMemoryDomain{static_cast<uint32_t>(PayloadMemoryDomain::CPU_SHM)};
    uint32_t sharingMethod{static_cast<uint32_t>(PayloadMemorySharingMethod::POSIX_SHM)};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t poolDescriptorVersion{0U};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};
};

struct SubscriberRegistrationResponse {
    int32_t status{0};
    uint32_t subscriberId{0U};
    uint32_t subscriberSlot{INVALID_SUBSCRIBER_SLOT};
    uint32_t topicId{0U};
    uint32_t poolId{INVALID_POOL_ID};
    uint32_t payloadMemoryDomain{static_cast<uint32_t>(PayloadMemoryDomain::CPU_SHM)};
    uint32_t sharingMethod{static_cast<uint32_t>(PayloadMemorySharingMethod::POSIX_SHM)};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t poolDescriptorVersion{0U};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};
};

struct ClientRegistrationResponse {
    int32_t status{0};
    uint32_t clientId{INVALID_CLIENT_ID};
    uint32_t clientSlot{INVALID_CLIENT_SLOT};
    uint32_t serviceId{INVALID_SERVICE_ID};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};
};

struct ServerRegistrationResponse {
    int32_t status{0};
    uint32_t serverId{INVALID_SERVER_ID};
    uint32_t serverSlot{INVALID_SERVER_SLOT};
    uint32_t serviceId{INVALID_SERVICE_ID};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};
};

template <size_t Capacity>
inline bool AssignFixedString(char (&destination)[Capacity], std::string_view source) noexcept
{
    if (source.size() >= Capacity) {
        return false;
    }
    std::memset(destination, 0, Capacity);
    std::memcpy(destination, source.data(), source.size());
    return true;
}

template <size_t Capacity>
inline std::string FixedString(const char (&source)[Capacity])
{
    return std::string{source, std::find(source, source + Capacity, '\0')};
}

inline bool IsUnknownClassHash(const ServiceDescription& service) noexcept
{
    return service.classHash[0] == 0U && service.classHash[1] == 0U && service.classHash[2] == 0U &&
           service.classHash[3] == 0U;
}

inline bool ServiceTypesCompatible(const ServiceDescription& lhs, const ServiceDescription& rhs) noexcept
{
    if (FixedString(lhs.service) != FixedString(rhs.service)) {
        return false;
    }
    return IsUnknownClassHash(lhs) || IsUnknownClassHash(rhs) ||
           std::equal(std::begin(lhs.classHash), std::end(lhs.classHash), std::begin(rhs.classHash));
}

inline std::string BrokerTopicFromService(const ServiceDescription& service)
{
    if (FixedString(service.service) == "Introspection" && FixedString(service.instance) == "RouDi_ID") {
        return "__dma_broker/introspection/" + FixedString(service.event);
    }
    auto topic = FixedString(service.instance);
    while (!topic.empty() && topic.front() == '/') {
        topic.erase(topic.begin());
    }
    return topic;
}

inline ServiceDescription MakeServiceDescription(std::string_view rosType, std::string_view topic,
                                                 InterfaceSource source) noexcept
{
    ServiceDescription description{};
    (void)AssignFixedString(description.service, rosType);
    std::string normalizedTopic{topic};
    if (normalizedTopic.empty() || normalizedTopic.front() != '/') {
        normalizedTopic.insert(normalizedTopic.begin(), '/');
    }
    (void)AssignFixedString(description.instance, normalizedTopic);
    (void)AssignFixedString(description.event, "data");
    description.interfaceSource = static_cast<uint16_t>(source);
    return description;
}

inline ServiceDescription MakeRpcServiceDescription(std::string_view rosType, std::string_view serviceName,
                                                    InterfaceSource source) noexcept
{
    auto description = MakeServiceDescription(rosType, serviceName, source);
    (void)AssignFixedString(description.event, "rpc");
    return description;
}
} // namespace dma_broker

#endif // DMA_BROKER_RUNTIME_REGISTRATION_TYPES_HPP
