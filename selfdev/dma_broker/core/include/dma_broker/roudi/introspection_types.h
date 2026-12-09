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

#ifndef DMA_BROKER_ROUDI_INTROSPECTION_TYPES_HPP
#define DMA_BROKER_ROUDI_INTROSPECTION_TYPES_HPP

#include "dma_broker/runtime/registration_types.h"

#include <cstdint>
#include <type_traits>

namespace dma_broker {

constexpr const char INTROSPECTION_SERVICE[] = "Introspection";
constexpr const char INTROSPECTION_INSTANCE[] = "RouDi_ID";
constexpr const char PROCESS_INTROSPECTION_EVENT[] = "Process";
constexpr const char PORT_INTROSPECTION_EVENT[] = "Port";
constexpr const char PROCESS_INTROSPECTION_TOPIC[] = "__dma_broker/introspection/Process";
constexpr const char PORT_INTROSPECTION_TOPIC[] = "__dma_broker/introspection/Port";

struct NodeIntrospectionData {
    uint32_t nodeId{INVALID_NODE_ID};
    uint32_t domainId{0U};
    uint64_t deviceIdentifier{0U};
    char nodeName[ROS_NODE_NAME_LENGTH]{};
    char nodeNamespace[ROS_NAMESPACE_LENGTH]{};
};

struct ProcessIntrospectionData {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    int32_t pid{0};
    uint32_t nodeCount{0U};
    char runtimeName[PROCESS_NAME_LENGTH]{};
    uint32_t nodeIds[MAX_NODES_PER_RUNTIME]{};
};

struct ProcessIntrospectionFieldTopic {
    uint32_t processCount{0U};
    uint32_t nodeCount{0U};
    ProcessIntrospectionData processes[MAX_RUNTIMES]{};
    NodeIntrospectionData nodes[MAX_NODES]{};
};

struct PortIntrospectionData {
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    uint32_t domainId{0U};
    ServiceDescription service{};
    QosProfile qos{};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};
};

struct PublisherPortIntrospectionData {
    PortIntrospectionData common{};
    uint32_t publisherId{INVALID_PUBLISHER_ID};
    PublisherOptions options{};
};

struct SubscriberPortIntrospectionData {
    PortIntrospectionData common{};
    uint32_t subscriberId{0U};
    SubscriberOptions options{};
};

struct ClientPortIntrospectionData {
    PortIntrospectionData common{};
    uint32_t clientId{INVALID_CLIENT_ID};
    ClientOptions options{};
};

struct ServicePortIntrospectionData {
    PortIntrospectionData common{};
    uint32_t serverId{INVALID_SERVER_ID};
    ServerOptions options{};
};

struct PortIntrospectionFieldTopic {
    uint32_t publisherCount{0U};
    uint32_t subscriberCount{0U};
    uint32_t clientCount{0U};
    uint32_t serviceCount{0U};
    PublisherPortIntrospectionData publishers[MAX_PUBLISHERS]{};
    SubscriberPortIntrospectionData subscribers[MAX_SUBSCRIBERS]{};
    ClientPortIntrospectionData clients[MAX_CLIENTS]{};
    ServicePortIntrospectionData services[MAX_SERVERS]{};
};

enum class EndpointKind : uint8_t {
    PUBLISHER = 1U,
    SUBSCRIBER = 2U,
    CLIENT = 3U,
    SERVICE = 4U,
};

inline ServiceDescription IntrospectionServiceDescription(const char* event) noexcept
{
    ServiceDescription service{};
    (void)AssignFixedString(service.service, INTROSPECTION_SERVICE);
    (void)AssignFixedString(service.instance, INTROSPECTION_INSTANCE);
    (void)AssignFixedString(service.event, event);
    service.interfaceSource = static_cast<uint16_t>(InterfaceSource::INTERNAL);
    return service;
}

inline void MakeEndpointGid(uint8_t (&gid)[ENDPOINT_GID_LENGTH], EndpointKind kind, uint32_t runtimeId, uint32_t nodeId,
                            uint32_t endpointId, uint32_t domainId, uint32_t endpointSlot = UINT32_MAX) noexcept
{
    for (auto& value : gid) {
        value = 0U;
    }
    gid[0] = 'D';
    gid[1] = 'M';
    gid[2] = 'A';
    gid[3] = 'B';
    gid[4] = 1U;
    gid[5] = static_cast<uint8_t>(kind);
    if (endpointSlot <= UINT16_MAX) {
        gid[6] = static_cast<uint8_t>(endpointSlot & 0xFFU);
        gid[7] = static_cast<uint8_t>((endpointSlot >> 8U) & 0xFFU);
    }
    const uint32_t values[] = {runtimeId, nodeId, endpointId, domainId};
    for (uint32_t valueIndex = 0U; valueIndex < 4U; ++valueIndex) {
        const uint32_t offset = 8U + valueIndex * 4U;
        const uint32_t value = values[valueIndex];
        gid[offset] = static_cast<uint8_t>(value & 0xFFU);
        gid[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
        gid[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
        gid[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    }
}

inline uint32_t EndpointSlotFromGid(const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    return static_cast<uint32_t>(gid[6]) | (static_cast<uint32_t>(gid[7]) << 8U);
}

inline uint32_t EndpointIdFromGid(const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    return static_cast<uint32_t>(gid[16]) | (static_cast<uint32_t>(gid[17]) << 8U) |
           (static_cast<uint32_t>(gid[18]) << 16U) | (static_cast<uint32_t>(gid[19]) << 24U);
}

static_assert(std::is_trivially_copyable<ProcessIntrospectionFieldTopic>::value,
              "process introspection snapshot must be plain shared-memory data");
static_assert(std::is_trivially_copyable<PortIntrospectionFieldTopic>::value,
              "port introspection snapshot must be plain shared-memory data");

} // namespace dma_broker

#endif // DMA_BROKER_ROUDI_INTROSPECTION_TYPES_HPP
