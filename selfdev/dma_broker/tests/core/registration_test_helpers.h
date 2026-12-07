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

#ifndef DMA_BROKER_TESTS_REGISTRATION_TEST_HELPERS_HPP
#define DMA_BROKER_TESTS_REGISTRATION_TEST_HELPERS_HPP

#include "dma_broker/runtime/registration_types.h"

#include <cstdint>
#include <string_view>

namespace dma_broker {
namespace registration_test {

inline NodeRegistrationRequest MakeNodeRequest(uint32_t runtimeId, std::string_view name = "camera_node",
                                               std::string_view nodeNamespace = "/sensorhub", uint32_t domainId = 7U,
                                               uint64_t deviceIdentifier = 42U) noexcept
{
    NodeRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.domainId = domainId;
    request.deviceIdentifier = deviceIdentifier;
    (void)AssignFixedString(request.nodeName, name);
    (void)AssignFixedString(request.nodeNamespace, nodeNamespace);
    return request;
}

inline PublisherRegistrationRequest MakePublisherRequest(
    uint32_t runtimeId, uint32_t nodeId, std::string_view type = "dma_broker_msgs/msg/Nv12Frame1280x800",
    std::string_view topic = "/camera/front") noexcept
{
    PublisherRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service = MakeServiceDescription(type, topic, InterfaceSource::RMW_DMA);
    request.options.historyCapacity = 0U;
    request.options.offerOnCreate = 1U;
    request.qos.history = 1U;
    request.qos.reliability = 2U;
    request.qos.durability = 3U;
    request.qos.liveliness = 4U;
    request.qos.avoidRosNamespaceConventions = 1U;
    request.qos.depth = 8U;
    request.qos.deadline = Duration{3U, 4U};
    request.qos.lifespan = Duration{5U, 6U};
    request.qos.livelinessLeaseDuration = Duration{7U, 8U};
    return request;
}

inline SubscriberRegistrationRequest MakeSubscriberRequest(
    uint32_t runtimeId, uint32_t nodeId, std::string_view type = "dma_broker_msgs/msg/Nv12Frame1280x800",
    std::string_view topic = "/camera/front") noexcept
{
    SubscriberRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service = MakeServiceDescription(type, topic, InterfaceSource::RMW_DMA);
    request.options.queueCapacity = 32U;
    request.options.subscribeOnCreate = 1U;
    request.qos.history = 1U;
    request.qos.reliability = 2U;
    request.qos.durability = 3U;
    request.qos.liveliness = 4U;
    request.qos.avoidRosNamespaceConventions = 1U;
    request.qos.depth = 32U;
    request.qos.deadline = Duration{9U, 10U};
    request.qos.lifespan = Duration{11U, 12U};
    request.qos.livelinessLeaseDuration = Duration{13U, 14U};
    return request;
}

inline ClientRegistrationRequest MakeClientRequest(uint32_t runtimeId, uint32_t nodeId,
                                                   std::string_view type = "example_interfaces/srv/AddTwoInts",
                                                   std::string_view serviceName = "/calculator/add") noexcept
{
    ClientRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service = MakeRpcServiceDescription(type, serviceName, InterfaceSource::RMW_DMA);
    request.options.responseQueueCapacity = 16U;
    request.options.connectOnCreate = 1U;
    return request;
}

inline ServerRegistrationRequest MakeServerRequest(uint32_t runtimeId, uint32_t nodeId,
                                                   std::string_view type = "example_interfaces/srv/AddTwoInts",
                                                   std::string_view serviceName = "/calculator/add") noexcept
{
    ServerRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service = MakeRpcServiceDescription(type, serviceName, InterfaceSource::RMW_DMA);
    request.options.requestQueueCapacity = 24U;
    request.options.offerOnCreate = 1U;
    return request;
}

inline void SetClassHash(ServiceDescription& service, uint32_t seed) noexcept
{
    for (uint32_t index = 0U; index < 4U; ++index) {
        service.classHash[index] = seed + index;
    }
}

} // namespace registration_test
} // namespace dma_broker

#endif // DMA_BROKER_TESTS_REGISTRATION_TEST_HELPERS_HPP
