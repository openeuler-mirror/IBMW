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

#include "dma_broker/internal/roudi/introspection/port_introspection.h"

#include <cstring>

namespace dma_broker {
namespace {
bool IsValidService(const ServiceDescription& service) noexcept
{
    return !FixedString(service.service).empty() && !FixedString(service.instance).empty() &&
           !FixedString(service.event).empty();
}

bool IsValidEndpointIdentity(uint32_t runtimeId, uint32_t nodeId, uint32_t endpointId) noexcept
{
    return runtimeId != 0U && runtimeId != INVALID_RUNTIME_ID && nodeId != 0U && nodeId != INVALID_NODE_ID &&
           endpointId != 0U && endpointId != UINT32_MAX;
}
} // namespace

PortIntrospection::~PortIntrospection() noexcept
{
    Stop();
}

bool PortIntrospection::CanRegister(uint32_t domainId, const ServiceDescription& service) const noexcept
{
    if (!IsValidService(service)) {
        return false;
    }
    if (IsInternal(service)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(dataMutex_);
    return !ServiceConflictsLocked(domainId, service);
}

bool PortIntrospection::AddPublisher(uint32_t domainId, uint32_t publisherId,
                                     const PublisherRegistrationRequest& request,
                                     const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (!IsValidService(request.service)) {
        return false;
    }
    if (IsInternal(request.service)) {
        return true;
    }
    if (!IsValidEndpointIdentity(request.runtimeId, request.nodeId, publisherId) ||
        request.options.historyCapacity != 0U || request.options.offerOnCreate > 1U) {
        return false;
    }
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& publisher : publishers_) {
            if (publisher.active && publisher.data.publisherId == publisherId) {
                return false;
            }
        }
        if (ServiceConflictsLocked(domainId, request.service)) {
            return false;
        }
        for (auto& publisher : publishers_) {
            if (!publisher.active) {
                publisher.active = true;
                publisher.data.common.runtimeId = request.runtimeId;
                publisher.data.common.nodeId = request.nodeId;
                publisher.data.common.domainId = domainId;
                publisher.data.common.service = request.service;
                publisher.data.common.qos = request.qos;
                std::memcpy(publisher.data.common.endpointGid, gid, ENDPOINT_GID_LENGTH);
                publisher.data.publisherId = publisherId;
                publisher.data.options = request.options;
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
    return added;
}

bool PortIntrospection::AddSubscriber(uint32_t domainId, uint32_t subscriberId,
                                      const SubscriberRegistrationRequest& request,
                                      const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (!IsValidService(request.service)) {
        return false;
    }
    if (IsInternal(request.service)) {
        return true;
    }
    if (!IsValidEndpointIdentity(request.runtimeId, request.nodeId, subscriberId) ||
        request.options.queueCapacity == 0U || request.options.queueCapacity > SUBSCRIBER_QUEUE_CAPACITY ||
        request.options.subscribeOnCreate > 1U) {
        return false;
    }
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& subscriber : subscribers_) {
            if (subscriber.active && subscriber.data.subscriberId == subscriberId) {
                return false;
            }
        }
        if (ServiceConflictsLocked(domainId, request.service)) {
            return false;
        }
        for (auto& subscriber : subscribers_) {
            if (!subscriber.active) {
                subscriber.active = true;
                subscriber.data.common.runtimeId = request.runtimeId;
                subscriber.data.common.nodeId = request.nodeId;
                subscriber.data.common.domainId = domainId;
                subscriber.data.common.service = request.service;
                subscriber.data.common.qos = request.qos;
                std::memcpy(subscriber.data.common.endpointGid, gid, ENDPOINT_GID_LENGTH);
                subscriber.data.subscriberId = subscriberId;
                subscriber.data.options = request.options;
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
    return added;
}

bool PortIntrospection::AddClient(uint32_t domainId, uint32_t clientId, const ClientRegistrationRequest& request,
                                  const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (!IsValidService(request.service) || FixedString(request.service.event) != "rpc" ||
        !IsValidEndpointIdentity(request.runtimeId, request.nodeId, clientId) ||
        request.options.responseQueueCapacity == 0U || request.options.responseQueueCapacity > RPC_QUEUE_CAPACITY ||
        request.options.connectOnCreate > 1U) {
        return false;
    }
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& client : clients_) {
            if (client.active && client.data.clientId == clientId) {
                return false;
            }
        }
        if (ServiceConflictsLocked(domainId, request.service)) {
            return false;
        }
        for (auto& client : clients_) {
            if (!client.active) {
                client.active = true;
                client.data.common.runtimeId = request.runtimeId;
                client.data.common.nodeId = request.nodeId;
                client.data.common.domainId = domainId;
                client.data.common.service = request.service;
                std::memcpy(client.data.common.endpointGid, gid, ENDPOINT_GID_LENGTH);
                client.data.clientId = clientId;
                client.data.options = request.options;
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
    return added;
}

bool PortIntrospection::AddServer(uint32_t domainId, uint32_t serverId, const ServerRegistrationRequest& request,
                                  const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept
{
    if (!IsValidService(request.service) || FixedString(request.service.event) != "rpc" ||
        !IsValidEndpointIdentity(request.runtimeId, request.nodeId, serverId) ||
        request.options.requestQueueCapacity == 0U || request.options.requestQueueCapacity > RPC_QUEUE_CAPACITY ||
        request.options.offerOnCreate > 1U) {
        return false;
    }
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& service : services_) {
            if (service.active && service.data.serverId == serverId) {
                return false;
            }
        }
        if (ServiceConflictsLocked(domainId, request.service)) {
            return false;
        }
        for (auto& service : services_) {
            if (!service.active) {
                service.active = true;
                service.data.common.runtimeId = request.runtimeId;
                service.data.common.nodeId = request.nodeId;
                service.data.common.domainId = domainId;
                service.data.common.service = request.service;
                std::memcpy(service.data.common.endpointGid, gid, ENDPOINT_GID_LENGTH);
                service.data.serverId = serverId;
                service.data.options = request.options;
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
    return added;
}

bool PortIntrospection::RemovePublisher(uint32_t runtimeId, uint32_t publisherId) noexcept
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& publisher : publishers_) {
            if (publisher.active && publisher.data.common.runtimeId == runtimeId &&
                publisher.data.publisherId == publisherId) {
                publisher = PublisherEntry{};
                removed = true;
                break;
            }
        }
    }
    if (removed) {
        (void)Send();
    }
    return removed;
}

bool PortIntrospection::RemoveSubscriber(uint32_t runtimeId, uint32_t subscriberId) noexcept
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& subscriber : subscribers_) {
            if (subscriber.active && subscriber.data.common.runtimeId == runtimeId &&
                subscriber.data.subscriberId == subscriberId) {
                subscriber = SubscriberEntry{};
                removed = true;
                break;
            }
        }
    }
    if (removed) {
        (void)Send();
    }
    return removed;
}

bool PortIntrospection::RemoveClient(uint32_t runtimeId, uint32_t clientId) noexcept
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& client : clients_) {
            if (client.active && client.data.common.runtimeId == runtimeId && client.data.clientId == clientId) {
                client = ClientEntry{};
                removed = true;
                break;
            }
        }
    }
    if (removed) {
        (void)Send();
    }
    return removed;
}

bool PortIntrospection::RemoveServer(uint32_t runtimeId, uint32_t serverId) noexcept
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& service : services_) {
            if (service.active && service.data.common.runtimeId == runtimeId && service.data.serverId == serverId) {
                service = ServiceEntry{};
                removed = true;
                break;
            }
        }
    }
    if (removed) {
        (void)Send();
    }
    return removed;
}

uint32_t PortIntrospection::RemoveRuntime(uint32_t runtimeId) noexcept
{
    uint32_t removed = 0U;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& publisher : publishers_) {
            if (publisher.active && publisher.data.common.runtimeId == runtimeId) {
                publisher = PublisherEntry{};
                ++removed;
            }
        }
        for (auto& subscriber : subscribers_) {
            if (subscriber.active && subscriber.data.common.runtimeId == runtimeId) {
                subscriber = SubscriberEntry{};
                ++removed;
            }
        }
        for (auto& client : clients_) {
            if (client.active && client.data.common.runtimeId == runtimeId) {
                client = ClientEntry{};
                ++removed;
            }
        }
        for (auto& service : services_) {
            if (service.active && service.data.common.runtimeId == runtimeId) {
                service = ServiceEntry{};
                ++removed;
            }
        }
    }
    if (removed > 0U) {
        (void)Send();
    }
    return removed;
}

bool PortIntrospection::HasEndpointsForNode(uint32_t nodeId) const noexcept
{
    std::lock_guard<std::mutex> lock(dataMutex_);
    for (const auto& publisher : publishers_) {
        if (publisher.active && publisher.data.common.nodeId == nodeId) {
            return true;
        }
    }
    for (const auto& subscriber : subscribers_) {
        if (subscriber.active && subscriber.data.common.nodeId == nodeId) {
            return true;
        }
    }
    for (const auto& client : clients_) {
        if (client.active && client.data.common.nodeId == nodeId) {
            return true;
        }
    }
    for (const auto& service : services_) {
        if (service.active && service.data.common.nodeId == nodeId) {
            return true;
        }
    }
    return false;
}

void PortIntrospection::RegisterPublisherPort(std::unique_ptr<Publisher> publisher) noexcept
{
    std::lock_guard<std::mutex> lock(sendMutex_);
    publisher_ = std::move(publisher);
}

void PortIntrospection::ReportMessage() noexcept
{
    (void)Send();
}

void PortIntrospection::Run() noexcept
{
    if (thread_.joinable()) {
        return;
    }
    stopRequested_.store(false, std::memory_order_release);
    thread_ = std::thread([this]() {
        while (!stopRequested_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(sendInterval_);
            if (!stopRequested_.load(std::memory_order_acquire)) {
                (void)Send();
            }
        }
    });
}

void PortIntrospection::Stop() noexcept
{
    stopRequested_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void PortIntrospection::SetSendInterval(std::chrono::milliseconds interval) noexcept
{
    if (interval.count() > 0) {
        sendInterval_ = interval;
    }
}

bool PortIntrospection::Send() noexcept
{
    std::lock_guard<std::mutex> sendLock(sendMutex_);
    if (!publisher_ || !publisher_->IsValid()) {
        return false;
    }
    auto data = std::make_unique<PortIntrospectionFieldTopic>(Snapshot());
    const ChunkSettings settings{static_cast<uint32_t>(sizeof(*data)), alignof(PortIntrospectionFieldTopic)};
    const auto loan = publisher_->LoanChunk(settings);
    if (loan.error != PublisherLoanError::OK || !loan.chunk || !loan.payload.CanCpuAccessDirectly()) {
        return false;
    }
    std::memcpy(loan.payload.payloadAddress, data.get(), sizeof(*data));
    return publisher_->PublishChunk(*loan.chunk, static_cast<uint32_t>(sizeof(*data)),
                                    sequence_.fetch_add(1U, std::memory_order_relaxed));
}

PortIntrospectionFieldTopic PortIntrospection::Snapshot() const noexcept
{
    PortIntrospectionFieldTopic output{};
    std::lock_guard<std::mutex> lock(dataMutex_);
    for (const auto& publisher : publishers_) {
        if (publisher.active && output.publisherCount < MAX_PUBLISHERS) {
            output.publishers[output.publisherCount++] = publisher.data;
        }
    }
    for (const auto& subscriber : subscribers_) {
        if (subscriber.active && output.subscriberCount < MAX_SUBSCRIBERS) {
            output.subscribers[output.subscriberCount++] = subscriber.data;
        }
    }
    for (const auto& client : clients_) {
        if (client.active && output.clientCount < MAX_CLIENTS) {
            output.clients[output.clientCount++] = client.data;
        }
    }
    for (const auto& service : services_) {
        if (service.active && output.serviceCount < MAX_SERVERS) {
            output.services[output.serviceCount++] = service.data;
        }
    }
    return output;
}

bool PortIntrospection::IsInternal(const ServiceDescription& service) const noexcept
{
    return FixedString(service.service) == INTROSPECTION_SERVICE &&
           FixedString(service.instance) == INTROSPECTION_INSTANCE;
}

bool PortIntrospection::ServiceConflictsLocked(uint32_t domainId, const ServiceDescription& service) const noexcept
{
    const auto instance = FixedString(service.instance);
    const auto event = FixedString(service.event);
    const auto conflicts = [&domainId, &instance, &event, &service](const PortIntrospectionData& existing) {
        return existing.domainId == domainId && FixedString(existing.service.instance) == instance &&
               FixedString(existing.service.event) == event && !ServiceTypesCompatible(existing.service, service);
    };
    for (const auto& publisher : publishers_) {
        if (publisher.active && conflicts(publisher.data.common)) {
            return true;
        }
    }
    for (const auto& subscriber : subscribers_) {
        if (subscriber.active && conflicts(subscriber.data.common)) {
            return true;
        }
    }
    for (const auto& client : clients_) {
        if (client.active && conflicts(client.data.common)) {
            return true;
        }
    }
    for (const auto& registeredService : services_) {
        if (registeredService.active && conflicts(registeredService.data.common)) {
            return true;
        }
    }
    return false;
}

} // namespace dma_broker
