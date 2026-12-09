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

#ifndef DMA_BROKER_INTERNAL_ROUDI_PORTS_SERVICE_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_ROUDI_PORTS_SERVICE_REGISTRY_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/runtime/registration_types.h"

#include <cstdint>

namespace dma_broker {

class ServiceRegistry {
public:
    explicit ServiceRegistry(MemoryManager& memory) noexcept;

    bool RegisterClientLocked(const ClientRegistrationRequest& request, uint32_t domainId, uint32_t& outClientId,
                              uint32_t& outClientSlot, uint32_t& outServiceId,
                              uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept;
    bool RegisterServerLocked(const ServerRegistrationRequest& request, uint32_t domainId, uint32_t& outServerId,
                              uint32_t& outServerSlot, uint32_t& outServiceId,
                              uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept;

    bool UnregisterClient(uint32_t runtimeId, uint32_t clientId, uint32_t& freedChunks,
                          bool ownerRuntimeDead = false) noexcept;
    bool UnregisterServer(uint32_t runtimeId, uint32_t serverId, uint32_t& freedChunks,
                          bool ownerRuntimeDead = false) noexcept;
    uint32_t ReclaimRuntime(uint32_t runtimeId) noexcept;

    uint32_t ActiveClients() const noexcept;
    uint32_t ActiveServers() const noexcept;

private:
    ServiceData* FindServiceLocked(uint32_t domainId, const ServiceDescription& service) noexcept;
    ServiceData* FindOrCreateServiceLocked(uint32_t domainId, const ServiceDescription& service) noexcept;
    void MatchServiceLocked(ServiceData& service) noexcept;
    void RemoveServiceIfUnusedLocked(ServiceData& service) noexcept;
    void DetachReceiverFromWaitSetLocked(RpcReceiverData& receiver, WaitSetAttachmentKind kind,
                                         uint32_t endpointId) noexcept;

    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_PORTS_SERVICE_REGISTRY_HPP
