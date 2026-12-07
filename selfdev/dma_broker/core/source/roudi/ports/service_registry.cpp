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

#include "dma_broker/internal/roudi/ports/service_registry.h"

#include "dma_broker/internal/popo/building_blocks/rpc_chunk_receiver.h"
#include "dma_broker/internal/popo/building_blocks/rpc_chunk_sender.h"
#include "dma_broker/roudi/introspection_types.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace dma_broker {
namespace {
uint32_t NextGeneration(uint32_t current) noexcept
{
    const uint32_t next = current + 1U;
    return next == 0U ? 1U : next;
}

uint32_t NextEndpointId(uint32_t& counter, uint32_t invalid) noexcept
{
    uint32_t id = counter++;
    if (id == 0U || id == invalid) {
        id = counter++;
    }
    return id;
}

bool ServiceKeyEqual(const ServiceData& existing, uint32_t domainId, const ServiceDescription& requested) noexcept
{
    return existing.active.load(std::memory_order_acquire) != 0U && existing.domainId == domainId &&
           FixedString(existing.description.instance) == FixedString(requested.instance) &&
           FixedString(existing.description.event) == FixedString(requested.event);
}

bool ValidServiceDescription(const ServiceDescription& service) noexcept
{
    return !FixedString(service.service).empty() && !FixedString(service.instance).empty() &&
           FixedString(service.event) == "rpc";
}

void ResetReceiver(RpcReceiverData& receiver, uint32_t capacity, uint32_t maxHeld) noexcept
{
    receiver.chunkQueue.Reset();
    receiver.usedChunks.Reset(maxHeld);
    receiver.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_relaxed);
    receiver.producerOperations.store(0U, std::memory_order_relaxed);
    receiver.receiverOperations.store(0U, std::memory_order_relaxed);
    receiver.queuedCount.store(0U, std::memory_order_relaxed);
    receiver.userHeld.store(0U, std::memory_order_relaxed);
    receiver.queueCapacity = capacity;
    receiver.maxHeld = maxHeld;
}

void ClearClientMatch(ClientPortData& client) noexcept
{
    client.matchedServerGeneration.store(0U, std::memory_order_relaxed);
    client.matchedServerSlot.store(INVALID_SERVER_SLOT, std::memory_order_relaxed);
    client.matchedServerId.store(INVALID_SERVER_ID, std::memory_order_release);
}
} // namespace

ServiceRegistry::ServiceRegistry(MemoryManager& memory) noexcept : memory_(memory) {}

ServiceData* ServiceRegistry::FindServiceLocked(uint32_t domainId, const ServiceDescription& service) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        return nullptr;
    }
    for (auto& candidate : state->popo.services) {
        if (ServiceKeyEqual(candidate, domainId, service)) {
            return &candidate;
        }
    }
    return nullptr;
}

ServiceData* ServiceRegistry::FindOrCreateServiceLocked(uint32_t domainId, const ServiceDescription& service) noexcept
{
    auto* state = memory_.State();
    if (!state || !ValidServiceDescription(service)) {
        return nullptr;
    }
    if (auto* existing = FindServiceLocked(domainId, service)) {
        return ServiceTypesCompatible(existing->description, service) ? existing : nullptr;
    }
    for (auto& candidate : state->popo.services) {
        if (candidate.active.load(std::memory_order_acquire) != 0U) {
            continue;
        }
        candidate.generation.store(NextGeneration(candidate.generation.load(std::memory_order_relaxed)),
                                   std::memory_order_relaxed);
        candidate.serviceId = NextEndpointId(state->popo.nextServiceId, INVALID_SERVICE_ID);
        candidate.domainId = domainId;
        candidate.description = service;
        candidate.serverId = INVALID_SERVER_ID;
        candidate.serverSlot = INVALID_SERVER_SLOT;
        candidate.serverGeneration = 0U;
        candidate.clientCount = 0U;
        std::fill(std::begin(candidate.clientIds), std::end(candidate.clientIds), INVALID_CLIENT_ID);
        std::fill(std::begin(candidate.clientSlots), std::end(candidate.clientSlots), INVALID_CLIENT_SLOT);
        std::fill(std::begin(candidate.clientGenerations), std::end(candidate.clientGenerations), 0U);
        candidate.active.store(1U, std::memory_order_release);
        return &candidate;
    }
    return nullptr;
}

bool ServiceRegistry::RegisterClientLocked(const ClientRegistrationRequest& request, uint32_t domainId,
                                           uint32_t& outClientId, uint32_t& outClientSlot, uint32_t& outServiceId,
                                           uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept
{
    auto* state = memory_.State();
    if (!state || request.runtimeId == INVALID_RUNTIME_ID || request.runtimeId == 0U ||
        request.nodeId == INVALID_NODE_ID || request.options.responseQueueCapacity == 0U ||
        request.options.responseQueueCapacity > RPC_QUEUE_CAPACITY) {
        return false;
    }
    auto* service = FindOrCreateServiceLocked(domainId, request.service);
    if (!service || service->clientCount >= MAX_CLIENTS_PER_SERVICE) {
        return false;
    }

    for (uint32_t slot = 0U; slot < MAX_CLIENTS; ++slot) {
        auto& client = state->popo.clientPorts[slot];
        if (client.lifecycle.load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::FREE)) {
            continue;
        }
        const uint32_t generation = NextGeneration(client.generation.load(std::memory_order_relaxed));
        const uint32_t clientId = NextEndpointId(state->popo.nextClientId, INVALID_CLIENT_ID);
        client.generation.store(generation, std::memory_order_relaxed);
        client.clientId.store(clientId, std::memory_order_relaxed);
        client.ownerRuntimeId = request.runtimeId;
        client.ownerNodeId = request.nodeId;
        client.serviceId = service->serviceId;
        client.connectOnCreate = request.options.connectOnCreate;
        client.senderOperations.store(0U, std::memory_order_relaxed);
        ClearClientMatch(client);
        ResetReceiver(client.responseReceiver, static_cast<uint32_t>(request.options.responseQueueCapacity),
                      state->popo.defaultMaxHeldPerSubscriber);
        MakeEndpointGid(client.endpointGid, EndpointKind::CLIENT, request.runtimeId, request.nodeId, clientId, domainId,
                        slot);

        const uint32_t index = service->clientCount++;
        service->clientIds[index] = clientId;
        service->clientSlots[index] = slot;
        service->clientGenerations[index] = generation;
        client.lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::ACTIVE), std::memory_order_release);
        MatchServiceLocked(*service);

        outClientId = clientId;
        outClientSlot = slot;
        outServiceId = service->serviceId;
        std::copy(std::begin(client.endpointGid), std::end(client.endpointGid), std::begin(outGid));
        return true;
    }
    RemoveServiceIfUnusedLocked(*service);
    return false;
}

bool ServiceRegistry::RegisterServerLocked(const ServerRegistrationRequest& request, uint32_t domainId,
                                           uint32_t& outServerId, uint32_t& outServerSlot, uint32_t& outServiceId,
                                           uint8_t (&outGid)[ENDPOINT_GID_LENGTH]) noexcept
{
    auto* state = memory_.State();
    if (!state || request.runtimeId == INVALID_RUNTIME_ID || request.runtimeId == 0U ||
        request.nodeId == INVALID_NODE_ID || request.options.requestQueueCapacity == 0U ||
        request.options.requestQueueCapacity > RPC_QUEUE_CAPACITY) {
        return false;
    }
    auto* service = FindOrCreateServiceLocked(domainId, request.service);
    if (!service || service->serverId != INVALID_SERVER_ID) {
        return false;
    }

    for (uint32_t slot = 0U; slot < MAX_SERVERS; ++slot) {
        auto& server = state->popo.serverPorts[slot];
        if (server.lifecycle.load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::FREE)) {
            continue;
        }
        const uint32_t generation = NextGeneration(server.generation.load(std::memory_order_relaxed));
        const uint32_t serverId = NextEndpointId(state->popo.nextServerId, INVALID_SERVER_ID);
        server.generation.store(generation, std::memory_order_relaxed);
        server.serverId.store(serverId, std::memory_order_relaxed);
        server.ownerRuntimeId = request.runtimeId;
        server.ownerNodeId = request.nodeId;
        server.serviceId = service->serviceId;
        server.senderOperations.store(0U, std::memory_order_relaxed);
        ResetReceiver(server.requestReceiver, static_cast<uint32_t>(request.options.requestQueueCapacity),
                      state->popo.defaultMaxHeldPerSubscriber);
        MakeEndpointGid(server.endpointGid, EndpointKind::SERVICE, request.runtimeId, request.nodeId, serverId,
                        domainId, slot);
        server.offering.store(request.options.offerOnCreate, std::memory_order_relaxed);
        server.lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::ACTIVE), std::memory_order_release);

        service->serverId = serverId;
        service->serverSlot = slot;
        service->serverGeneration = generation;
        MatchServiceLocked(*service);

        outServerId = serverId;
        outServerSlot = slot;
        outServiceId = service->serviceId;
        std::copy(std::begin(server.endpointGid), std::end(server.endpointGid), std::begin(outGid));
        return true;
    }
    RemoveServiceIfUnusedLocked(*service);
    return false;
}

void ServiceRegistry::MatchServiceLocked(ServiceData& service) noexcept
{
    auto* state = memory_.State();
    ServerPortData* server = nullptr;
    if (state && service.serverSlot < MAX_SERVERS) {
        auto& candidate = state->popo.serverPorts[service.serverSlot];
        if (IsRpcPortActive(candidate.lifecycle) &&
            candidate.serverId.load(std::memory_order_acquire) == service.serverId &&
            candidate.generation.load(std::memory_order_acquire) == service.serverGeneration &&
            candidate.offering.load(std::memory_order_acquire) != 0U) {
            server = &candidate;
        }
    }
    for (uint32_t i = 0U; state && i < service.clientCount; ++i) {
        const uint32_t slot = service.clientSlots[i];
        if (slot >= MAX_CLIENTS) {
            continue;
        }
        auto& client = state->popo.clientPorts[slot];
        if (!IsRpcPortActive(client.lifecycle) ||
            client.clientId.load(std::memory_order_acquire) != service.clientIds[i] ||
            client.generation.load(std::memory_order_acquire) != service.clientGenerations[i] ||
            client.connectOnCreate == 0U || !server) {
            ClearClientMatch(client);
            continue;
        }
        client.matchedServerSlot.store(service.serverSlot, std::memory_order_relaxed);
        client.matchedServerGeneration.store(service.serverGeneration, std::memory_order_relaxed);
        client.matchedServerId.store(service.serverId, std::memory_order_release);
    }
}

void ServiceRegistry::RemoveServiceIfUnusedLocked(ServiceData& service) noexcept
{
    if (service.clientCount != 0U || service.serverId != INVALID_SERVER_ID) {
        return;
    }
    service.serviceId = INVALID_SERVICE_ID;
    service.domainId = 0U;
    service.description = ServiceDescription{};
    service.serverSlot = INVALID_SERVER_SLOT;
    service.serverGeneration = 0U;
    service.active.store(0U, std::memory_order_release);
}

void ServiceRegistry::DetachReceiverFromWaitSetLocked(RpcReceiverData& receiver, WaitSetAttachmentKind kind,
                                                      uint32_t endpointId) noexcept
{
    auto* state = memory_.State();
    const auto binding =
        UnpackWaitSetBinding(receiver.waitsetBinding.exchange(NO_WAITSET_BINDING, std::memory_order_acq_rel));
    if (!state || !binding.Valid()) {
        return;
    }
    auto& waitset = state->popo.waitsets[binding.waitsetSlot];
    if (waitset.active.load(std::memory_order_acquire) != 0U &&
        waitset.waitsetId.load(std::memory_order_acquire) == binding.waitsetId &&
        waitset.attachmentKinds[binding.waitsetIndex].load(std::memory_order_acquire) == static_cast<uint8_t>(kind) &&
        waitset.attachmentIds[binding.waitsetIndex].load(std::memory_order_acquire) == endpointId) {
        waitset.attachmentIds[binding.waitsetIndex].store(0U, std::memory_order_release);
        waitset.attachmentKinds[binding.waitsetIndex].store(static_cast<uint8_t>(WaitSetAttachmentKind::NONE),
                                                            std::memory_order_release);
        waitset.activeNotifications[binding.waitsetIndex].store(0U, std::memory_order_release);
    }
}

namespace {
ServerPortData* FindOwnedServerLocked(SharedState& state, uint32_t runtimeId, uint32_t serverId) noexcept
{
    for (auto& candidate : state.popo.serverPorts) {
        if (IsRpcPortActive(candidate.lifecycle) && candidate.serverId.load(std::memory_order_acquire) == serverId &&
            candidate.ownerRuntimeId == runtimeId) {
            return &candidate;
        }
    }
    return nullptr;
}

void RemoveClientAssociationLocked(ServiceData& service, uint32_t clientId) noexcept
{
    for (uint32_t i = 0U; i < service.clientCount; ++i) {
        if (service.clientIds[i] != clientId) {
            continue;
        }
        const uint32_t last = service.clientCount - 1U;
        service.clientIds[i] = service.clientIds[last];
        service.clientSlots[i] = service.clientSlots[last];
        service.clientGenerations[i] = service.clientGenerations[last];
        service.clientIds[last] = INVALID_CLIENT_ID;
        service.clientSlots[last] = INVALID_CLIENT_SLOT;
        service.clientGenerations[last] = 0U;
        --service.clientCount;
        break;
    }
}

void ReclaimClosingRpcEndpoint(MemoryManager& memory, const std::atomic<uint32_t>& senderOperations,
                               RpcReceiverData& target, uint32_t runtimeId, LoanOwnerKind kind, bool ownerRuntimeDead,
                               uint32_t& freedChunks) noexcept
{
    if (!ownerRuntimeDead) {
        while (senderOperations.load(std::memory_order_acquire) != 0U ||
               target.producerOperations.load(std::memory_order_acquire) != 0U ||
               target.receiverOperations.load(std::memory_order_acquire) != 0U) {
            std::this_thread::yield();
        }
    }
    RpcChunkReceiver receiver{memory};
    freedChunks += receiver.Reclaim(target);
    RpcChunkSender sender{memory};
    freedChunks += sender.ReclaimOrphanLoans(runtimeId, kind);
}
} // namespace

bool ServiceRegistry::UnregisterClient(uint32_t runtimeId, uint32_t clientId, uint32_t& freedChunks,
                                       bool ownerRuntimeDead) noexcept
{
    freedChunks = 0U;
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || clientId == INVALID_CLIENT_ID) {
        return false;
    }
    ClientPortData* client = nullptr;
    ServiceData* service = nullptr;
    pthread_mutex_lock(&state->mutex);
    for (auto& candidate : state->popo.clientPorts) {
        if (IsRpcPortActive(candidate.lifecycle) && candidate.clientId.load(std::memory_order_acquire) == clientId &&
            candidate.ownerRuntimeId == runtimeId) {
            client = &candidate;
            break;
        }
    }
    if (!client) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }
    client->lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::CLOSING), std::memory_order_release);
    ClearClientMatch(*client);
    for (auto& candidate : state->popo.services) {
        if (candidate.active.load(std::memory_order_acquire) != 0U && candidate.serviceId == client->serviceId) {
            service = &candidate;
            break;
        }
    }
    if (service) {
        RemoveClientAssociationLocked(*service, clientId);
    }
    DetachReceiverFromWaitSetLocked(client->responseReceiver, WaitSetAttachmentKind::CLIENT_HAS_RESPONSE, clientId);
    pthread_mutex_unlock(&state->mutex);

    ReclaimClosingRpcEndpoint(memory_, client->senderOperations, client->responseReceiver, runtimeId,
                              LoanOwnerKind::CLIENT, ownerRuntimeDead, freedChunks);

    pthread_mutex_lock(&state->mutex);
    client->clientId.store(INVALID_CLIENT_ID, std::memory_order_relaxed);
    client->ownerRuntimeId = INVALID_RUNTIME_ID;
    client->ownerNodeId = INVALID_NODE_ID;
    client->serviceId = INVALID_SERVICE_ID;
    std::memset(client->endpointGid, 0, sizeof(client->endpointGid));
    client->lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::FREE), std::memory_order_release);
    if (service) {
        RemoveServiceIfUnusedLocked(*service);
    }
    pthread_mutex_unlock(&state->mutex);
    return true;
}

bool ServiceRegistry::UnregisterServer(uint32_t runtimeId, uint32_t serverId, uint32_t& freedChunks,
                                       bool ownerRuntimeDead) noexcept
{
    freedChunks = 0U;
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || serverId == INVALID_SERVER_ID) {
        return false;
    }
    ServiceData* service = nullptr;
    pthread_mutex_lock(&state->mutex);
    auto* server = FindOwnedServerLocked(*state, runtimeId, serverId);
    if (!server) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }
    server->lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::CLOSING), std::memory_order_release);
    server->offering.store(0U, std::memory_order_release);
    for (auto& candidate : state->popo.services) {
        if (candidate.active.load(std::memory_order_acquire) != 0U && candidate.serviceId == server->serviceId) {
            service = &candidate;
            service->serverId = INVALID_SERVER_ID;
            service->serverSlot = INVALID_SERVER_SLOT;
            service->serverGeneration = 0U;
            MatchServiceLocked(*service);
            break;
        }
    }
    DetachReceiverFromWaitSetLocked(server->requestReceiver, WaitSetAttachmentKind::SERVER_HAS_REQUEST, serverId);
    pthread_mutex_unlock(&state->mutex);

    ReclaimClosingRpcEndpoint(memory_, server->senderOperations, server->requestReceiver, runtimeId,
                              LoanOwnerKind::SERVER, ownerRuntimeDead, freedChunks);

    pthread_mutex_lock(&state->mutex);
    server->serverId.store(INVALID_SERVER_ID, std::memory_order_relaxed);
    server->ownerRuntimeId = INVALID_RUNTIME_ID;
    server->ownerNodeId = INVALID_NODE_ID;
    server->serviceId = INVALID_SERVICE_ID;
    std::memset(server->endpointGid, 0, sizeof(server->endpointGid));
    server->lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::FREE), std::memory_order_release);
    if (service) {
        RemoveServiceIfUnusedLocked(*service);
    }
    pthread_mutex_unlock(&state->mutex);
    return true;
}

uint32_t ServiceRegistry::ReclaimRuntime(uint32_t runtimeId) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID) {
        return 0U;
    }
    std::vector<uint32_t> clientIds;
    std::vector<uint32_t> serverIds;
    pthread_mutex_lock(&state->mutex);
    for (const auto& client : state->popo.clientPorts) {
        if (IsRpcPortActive(client.lifecycle) && client.ownerRuntimeId == runtimeId) {
            clientIds.push_back(client.clientId.load(std::memory_order_acquire));
        }
    }
    for (const auto& server : state->popo.serverPorts) {
        if (IsRpcPortActive(server.lifecycle) && server.ownerRuntimeId == runtimeId) {
            serverIds.push_back(server.serverId.load(std::memory_order_acquire));
        }
    }
    pthread_mutex_unlock(&state->mutex);

    uint32_t freed = 0U;
    for (const auto id : clientIds) {
        uint32_t endpointFreed = 0U;
        if (UnregisterClient(runtimeId, id, endpointFreed, true)) {
            freed += endpointFreed;
        }
    }
    for (const auto id : serverIds) {
        uint32_t endpointFreed = 0U;
        if (UnregisterServer(runtimeId, id, endpointFreed, true)) {
            freed += endpointFreed;
        }
    }
    return freed;
}

uint32_t ServiceRegistry::ActiveClients() const noexcept
{
    const auto* state = memory_.State();
    if (!state) {
        return 0U;
    }
    uint32_t count = 0U;
    for (const auto& client : state->popo.clientPorts) {
        count += IsRpcPortActive(client.lifecycle) ? 1U : 0U;
    }
    return count;
}

uint32_t ServiceRegistry::ActiveServers() const noexcept
{
    const auto* state = memory_.State();
    uint32_t count = 0U;
    if (!state) {
        return 0U;
    }
    for (const auto& server : state->popo.serverPorts) {
        count += IsRpcPortActive(server.lifecycle) ? 1U : 0U;
    }
    return count;
}

} // namespace dma_broker
