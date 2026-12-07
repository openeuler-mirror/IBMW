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

#include "dma_broker/internal/ipc/registration_serialization.h"

#include <iomanip>
#include <limits>
#include <sstream>

namespace dma_broker {
namespace {
void SerializeService(std::ostream& output, const ServiceDescription& service)
{
    output << std::quoted(FixedString(service.service)) << ' ' << std::quoted(FixedString(service.instance)) << ' '
           << std::quoted(FixedString(service.event));
    for (const auto value : service.classHash) {
        output << ' ' << value;
    }
    output << ' ' << service.interfaceSource;
}

void SerializeQos(std::ostream& output, const QosProfile& qos)
{
    output << ' ' << static_cast<uint32_t>(qos.history) << ' ' << static_cast<uint32_t>(qos.reliability) << ' '
           << static_cast<uint32_t>(qos.durability) << ' ' << static_cast<uint32_t>(qos.liveliness) << ' '
           << static_cast<uint32_t>(qos.avoidRosNamespaceConventions) << ' ' << qos.depth << ' ' << qos.deadline.sec
           << ' ' << qos.deadline.nsec << ' ' << qos.lifespan.sec << ' ' << qos.lifespan.nsec << ' '
           << qos.livelinessLeaseDuration.sec << ' ' << qos.livelinessLeaseDuration.nsec;
}

bool ReadByte(std::istream& input, uint8_t& value) noexcept
{
    uint32_t storage = 0U;
    if (!(input >> storage) || storage > std::numeric_limits<uint8_t>::max()) {
        return false;
    }
    value = static_cast<uint8_t>(storage);
    return true;
}

bool ReadBoolean(std::istream& input, uint8_t& value) noexcept
{
    return ReadByte(input, value) && value <= 1U;
}

bool HasNoTrailingFields(std::istream& input) noexcept
{
    input >> std::ws;
    return input.peek() == std::char_traits<char>::eof();
}

bool DeserializeServiceStable(std::istream& input, ServiceDescription& service) noexcept
{
    std::string type;
    std::string instance;
    std::string event;
    uint32_t hash[4]{};
    uint32_t source = 0U;
    if (!(input >> std::quoted(type) >> std::quoted(instance) >> std::quoted(event) >> hash[0] >> hash[1] >> hash[2] >>
          hash[3] >> source) ||
        source > std::numeric_limits<uint16_t>::max()) {
        return false;
    }
    service = ServiceDescription{};
    if (!AssignFixedString(service.service, type) || !AssignFixedString(service.instance, instance) ||
        !AssignFixedString(service.event, event)) {
        return false;
    }
    std::copy(std::begin(hash), std::end(hash), std::begin(service.classHash));
    service.interfaceSource = static_cast<uint16_t>(source);
    return true;
}

bool DeserializeQos(std::istream& input, QosProfile& qos) noexcept
{
    qos = QosProfile{};
    return ReadByte(input, qos.history) && ReadByte(input, qos.reliability) && ReadByte(input, qos.durability) &&
           ReadByte(input, qos.liveliness) && ReadByte(input, qos.avoidRosNamespaceConventions) &&
           static_cast<bool>(input >> qos.depth >> qos.deadline.sec >> qos.deadline.nsec >> qos.lifespan.sec >>
                             qos.lifespan.nsec >> qos.livelinessLeaseDuration.sec >> qos.livelinessLeaseDuration.nsec);
}
} // namespace

std::string SerializeNodeRegistrationRequest(const NodeRegistrationRequest& request)
{
    std::ostringstream output;
    output << request.runtimeId << ' ' << request.domainId << ' ' << request.deviceIdentifier << ' '
           << std::quoted(FixedString(request.nodeName)) << ' ' << std::quoted(FixedString(request.nodeNamespace));
    return output.str();
}

std::string SerializePublisherRegistrationRequest(const PublisherRegistrationRequest& request)
{
    std::ostringstream output;
    output << request.runtimeId << ' ' << request.nodeId << ' ';
    SerializeService(output, request.service);
    output << ' ' << request.options.historyCapacity << ' ' << static_cast<uint32_t>(request.options.offerOnCreate);
    SerializeQos(output, request.qos);
    return output.str();
}

std::string SerializeSubscriberRegistrationRequest(const SubscriberRegistrationRequest& request)
{
    std::ostringstream output;
    output << request.runtimeId << ' ' << request.nodeId << ' ';
    SerializeService(output, request.service);
    output << ' ' << request.options.queueCapacity << ' ' << static_cast<uint32_t>(request.options.subscribeOnCreate);
    SerializeQos(output, request.qos);
    return output.str();
}

std::string SerializeClientRegistrationRequest(const ClientRegistrationRequest& request)
{
    std::ostringstream output;
    output << request.runtimeId << ' ' << request.nodeId << ' ';
    SerializeService(output, request.service);
    output << ' ' << request.options.responseQueueCapacity << ' '
           << static_cast<uint32_t>(request.options.connectOnCreate);
    return output.str();
}

std::string SerializeServerRegistrationRequest(const ServerRegistrationRequest& request)
{
    std::ostringstream output;
    output << request.runtimeId << ' ' << request.nodeId << ' ';
    SerializeService(output, request.service);
    output << ' ' << request.options.requestQueueCapacity << ' '
           << static_cast<uint32_t>(request.options.offerOnCreate);
    return output.str();
}

bool DeserializeNodeRegistrationRequest(std::istream& input, NodeRegistrationRequest& request) noexcept
{
    std::string name;
    std::string namespaceValue;
    request = NodeRegistrationRequest{};
    return static_cast<bool>(input >> request.runtimeId >> request.domainId >> request.deviceIdentifier >>
                             std::quoted(name) >> std::quoted(namespaceValue)) &&
           AssignFixedString(request.nodeName, name) && AssignFixedString(request.nodeNamespace, namespaceValue) &&
           HasNoTrailingFields(input);
}

bool DeserializePublisherRegistrationRequest(std::istream& input, PublisherRegistrationRequest& request) noexcept
{
    request = PublisherRegistrationRequest{};
    uint8_t offerOnCreate = 0U;
    if (!(input >> request.runtimeId >> request.nodeId) || !DeserializeServiceStable(input, request.service) ||
        !(input >> request.options.historyCapacity) || !ReadBoolean(input, offerOnCreate) ||
        !DeserializeQos(input, request.qos) || !HasNoTrailingFields(input)) {
        return false;
    }
    request.options.offerOnCreate = offerOnCreate;
    return true;
}

bool DeserializeSubscriberRegistrationRequest(std::istream& input, SubscriberRegistrationRequest& request) noexcept
{
    request = SubscriberRegistrationRequest{};
    uint8_t subscribeOnCreate = 0U;
    if (!(input >> request.runtimeId >> request.nodeId) || !DeserializeServiceStable(input, request.service) ||
        !(input >> request.options.queueCapacity) || !ReadBoolean(input, subscribeOnCreate) ||
        !DeserializeQos(input, request.qos) || !HasNoTrailingFields(input)) {
        return false;
    }
    request.options.subscribeOnCreate = subscribeOnCreate;
    return true;
}

bool DeserializeClientRegistrationRequest(std::istream& input, ClientRegistrationRequest& request) noexcept
{
    request = ClientRegistrationRequest{};
    uint8_t connectOnCreate = 0U;
    if (!(input >> request.runtimeId >> request.nodeId) || !DeserializeServiceStable(input, request.service) ||
        !(input >> request.options.responseQueueCapacity) || !ReadBoolean(input, connectOnCreate) ||
        !HasNoTrailingFields(input)) {
        return false;
    }
    request.options.connectOnCreate = connectOnCreate;
    return true;
}

bool DeserializeServerRegistrationRequest(std::istream& input, ServerRegistrationRequest& request) noexcept
{
    request = ServerRegistrationRequest{};
    uint8_t offerOnCreate = 0U;
    if (!(input >> request.runtimeId >> request.nodeId) || !DeserializeServiceStable(input, request.service) ||
        !(input >> request.options.requestQueueCapacity) || !ReadBoolean(input, offerOnCreate) ||
        !HasNoTrailingFields(input)) {
        return false;
    }
    request.options.offerOnCreate = offerOnCreate;
    return true;
}

} // namespace dma_broker
