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

#ifndef DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PORT_INTROSPECTION_HPP
#define DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PORT_INTROSPECTION_HPP

#include "dma_broker/popo/publisher.h"
#include "dma_broker/roudi/introspection_types.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace dma_broker {

class PortIntrospection {
public:
    PortIntrospection() noexcept = default;
    ~PortIntrospection() noexcept;

    PortIntrospection(const PortIntrospection&) = delete;
    PortIntrospection& operator=(const PortIntrospection&) = delete;

    bool CanRegister(uint32_t domainId, const ServiceDescription& service) const noexcept;
    bool AddPublisher(uint32_t domainId, uint32_t publisherId, const PublisherRegistrationRequest& request,
                      const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool AddSubscriber(uint32_t domainId, uint32_t subscriberId, const SubscriberRegistrationRequest& request,
                       const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool AddClient(uint32_t domainId, uint32_t clientId, const ClientRegistrationRequest& request,
                   const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool AddServer(uint32_t domainId, uint32_t serverId, const ServerRegistrationRequest& request,
                   const uint8_t (&gid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool RemovePublisher(uint32_t runtimeId, uint32_t publisherId) noexcept;
    bool RemoveSubscriber(uint32_t runtimeId, uint32_t subscriberId) noexcept;
    bool RemoveClient(uint32_t runtimeId, uint32_t clientId) noexcept;
    bool RemoveServer(uint32_t runtimeId, uint32_t serverId) noexcept;
    uint32_t RemoveRuntime(uint32_t runtimeId) noexcept;
    bool HasEndpointsForNode(uint32_t nodeId) const noexcept;

    void RegisterPublisherPort(std::unique_ptr<Publisher> publisher) noexcept;
    void ReportMessage() noexcept;
    void Run() noexcept;
    void Stop() noexcept;
    void SetSendInterval(std::chrono::milliseconds interval) noexcept;
    bool Send() noexcept;
    PortIntrospectionFieldTopic Snapshot() const noexcept;

private:
    struct PublisherEntry {
        bool active{false};
        PublisherPortIntrospectionData data{};
    };
    struct SubscriberEntry {
        bool active{false};
        SubscriberPortIntrospectionData data{};
    };
    struct ClientEntry {
        bool active{false};
        ClientPortIntrospectionData data{};
    };
    struct ServiceEntry {
        bool active{false};
        ServicePortIntrospectionData data{};
    };

    bool IsInternal(const ServiceDescription& service) const noexcept;
    bool ServiceConflictsLocked(uint32_t domainId, const ServiceDescription& service) const noexcept;

    mutable std::mutex dataMutex_;
    std::mutex sendMutex_;
    std::array<PublisherEntry, MAX_PUBLISHERS> publishers_{};
    std::array<SubscriberEntry, MAX_SUBSCRIBERS> subscribers_{};
    std::array<ClientEntry, MAX_CLIENTS> clients_{};
    std::array<ServiceEntry, MAX_SERVERS> services_{};
    std::unique_ptr<Publisher> publisher_;
    std::thread thread_;
    std::atomic<bool> stopRequested_{false};
    std::atomic<uint64_t> sequence_{0U};
    std::chrono::milliseconds sendInterval_{1000};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PORT_INTROSPECTION_HPP
