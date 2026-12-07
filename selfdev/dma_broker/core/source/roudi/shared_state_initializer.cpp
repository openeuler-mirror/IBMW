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

#include "dma_broker/internal/roudi/shared_state_initializer.h"

#include <semaphore.h>

#include <atomic>
#include <cstring>

namespace dma_broker {
namespace {
void CopyString(char* destination, uint32_t capacity, const std::string& source) noexcept
{
    if (capacity == 0U) {
        return;
    }
    std::memset(destination, 0, capacity);
    std::strncpy(destination, source.c_str(), capacity - 1U);
}

bool PoolNameEquals(const char* lhs, const std::string& rhs) noexcept
{
    return std::strncmp(lhs, rhs.c_str(), POOL_NAME_LENGTH) == 0;
}
} // namespace

void InitializeSharedStateSyncPrimitives(SharedState& state) noexcept
{
    pthread_mutexattr_t mutexAttr{};
    pthread_mutexattr_init(&mutexAttr);
    pthread_mutexattr_setpshared(&mutexAttr, PTHREAD_PROCESS_SHARED);

    pthread_mutexattr_t robustMutexAttr{};
    pthread_mutexattr_init(&robustMutexAttr);
    pthread_mutexattr_setpshared(&robustMutexAttr, PTHREAD_PROCESS_SHARED);
    pthread_mutexattr_setrobust(&robustMutexAttr, PTHREAD_MUTEX_ROBUST);

    pthread_mutex_init(&state.mutex, &mutexAttr);

    for (auto& pool : state.mepoo.payloadPoolStates) {
        pthread_mutex_init(&pool.mutex, &mutexAttr);
    }

    for (auto& publisher : state.popo.publisherPorts) {
        pthread_mutex_init(&publisher.mutex, &robustMutexAttr);
    }

    pthread_mutexattr_destroy(&robustMutexAttr);
    pthread_mutexattr_destroy(&mutexAttr);

    for (auto& waitset : state.popo.waitsets) {
        sem_init(&waitset.notify, 1 /* pshared */, 0U);
    }
}

namespace {
void InitializeWaitsets(SharedState& state) noexcept
{
    for (auto& waitset : state.popo.waitsets) {
        waitset.active.store(0U, std::memory_order_relaxed);
        waitset.waitsetId.store(INVALID_WAITSET_ID, std::memory_order_relaxed);
        waitset.ownerRuntimeId = INVALID_RUNTIME_ID;
        waitset.waiterCount.store(0U, std::memory_order_relaxed);
        for (auto& active : waitset.activeNotifications) {
            active.store(0U, std::memory_order_relaxed);
        }
        for (auto& kind : waitset.attachmentKinds) {
            kind.store(static_cast<uint8_t>(WaitSetAttachmentKind::NONE), std::memory_order_relaxed);
        }
        for (auto& attachmentId : waitset.attachmentIds) {
            attachmentId.store(0U, std::memory_order_relaxed);
        }
    }
}

void InitializePubSubPorts(SharedState& state) noexcept
{
    for (auto& queue : state.popo.subscriberPorts) {
        queue.lifecycle.store(static_cast<uint32_t>(SubscriberPortLifecycle::FREE), std::memory_order_relaxed);
        queue.generation.store(0U, std::memory_order_relaxed);
        queue.subscriberId.store(0U, std::memory_order_relaxed);
        queue.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_relaxed);
        queue.receiverOperations.store(0U, std::memory_order_relaxed);
        queue.userHeld.store(0U, std::memory_order_relaxed);
        queue.overlimitTakeDrops.store(0U, std::memory_order_relaxed);
        queue.chunkQueue.Reset();
        queue.usedChunks.Reset(1U);
        queue.maxHeld = 1U;
    }
    for (auto& publisher : state.popo.publisherPorts) {
        publisher.subscriberCount = 0U;
        for (auto& slot : publisher.subscriberSlots) {
            slot = INVALID_SUBSCRIBER_SLOT;
        }
        for (auto& subscriberId : publisher.subscriberIds) {
            subscriberId = 0U;
        }
        for (auto& generation : publisher.subscriberGenerations) {
            generation = 0U;
        }
        publisher.loanedCount = 0U;
        for (auto& managementId : publisher.loanedManagementIds) {
            managementId = INVALID_CHUNK_MANAGEMENT_ID;
        }
    }
}

void InitializeServices(SharedState& state) noexcept
{
    for (auto& service : state.popo.services) {
        service.active.store(0U, std::memory_order_relaxed);
        service.generation.store(0U, std::memory_order_relaxed);
        service.serviceId = INVALID_SERVICE_ID;
        service.serverId = INVALID_SERVER_ID;
        service.serverSlot = INVALID_SERVER_SLOT;
        service.serverGeneration = 0U;
        service.clientCount = 0U;
        for (auto& clientId : service.clientIds) {
            clientId = INVALID_CLIENT_ID;
        }
        for (auto& clientSlot : service.clientSlots) {
            clientSlot = INVALID_CLIENT_SLOT;
        }
        for (auto& generation : service.clientGenerations) {
            generation = 0U;
        }
    }
}

void InitializeRpcPorts(SharedState& state) noexcept
{
    auto resetRpcReceiver = [](RpcReceiverData& receiver) {
        receiver.chunkQueue.Reset();
        receiver.usedChunks.Reset(1U);
        receiver.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_relaxed);
        receiver.producerOperations.store(0U, std::memory_order_relaxed);
        receiver.receiverOperations.store(0U, std::memory_order_relaxed);
        receiver.queuedCount.store(0U, std::memory_order_relaxed);
        receiver.userHeld.store(0U, std::memory_order_relaxed);
        receiver.queueCapacity = RPC_QUEUE_CAPACITY;
        receiver.maxHeld = 1U;
    };
    for (auto& client : state.popo.clientPorts) {
        client.lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::FREE), std::memory_order_relaxed);
        client.generation.store(0U, std::memory_order_relaxed);
        client.clientId.store(INVALID_CLIENT_ID, std::memory_order_relaxed);
        client.ownerRuntimeId = INVALID_RUNTIME_ID;
        client.ownerNodeId = INVALID_NODE_ID;
        client.serviceId = INVALID_SERVICE_ID;
        std::memset(client.endpointGid, 0, sizeof(client.endpointGid));
        client.matchedServerId.store(INVALID_SERVER_ID, std::memory_order_relaxed);
        client.matchedServerSlot.store(INVALID_SERVER_SLOT, std::memory_order_relaxed);
        client.matchedServerGeneration.store(0U, std::memory_order_relaxed);
        client.senderOperations.store(0U, std::memory_order_relaxed);
        client.connectOnCreate = 1U;
        resetRpcReceiver(client.responseReceiver);
    }
    for (auto& server : state.popo.serverPorts) {
        server.lifecycle.store(static_cast<uint32_t>(RpcPortLifecycle::FREE), std::memory_order_relaxed);
        server.generation.store(0U, std::memory_order_relaxed);
        server.serverId.store(INVALID_SERVER_ID, std::memory_order_relaxed);
        server.ownerRuntimeId = INVALID_RUNTIME_ID;
        server.ownerNodeId = INVALID_NODE_ID;
        server.serviceId = INVALID_SERVICE_ID;
        std::memset(server.endpointGid, 0, sizeof(server.endpointGid));
        server.senderOperations.store(0U, std::memory_order_relaxed);
        server.offering.store(0U, std::memory_order_relaxed);
        resetRpcReceiver(server.requestReceiver);
    }
}

void InitializeTopics(SharedState& state, const BrokerConfig& cfg) noexcept
{
    for (auto& topic : state.popo.topics) {
        topic.active = 0U;
        topic.configured = 0U;
        topic.topicId = 0U;
        topic.allocationKind = PayloadPoolKind::GENERAL;
        topic.specializedPoolId = INVALID_POOL_ID;
        topic.publisherCount = 0U;
        topic.subscriberCount = 0U;
        for (auto& slot : topic.subscriberSlots) {
            slot = INVALID_SUBSCRIBER_SLOT;
        }
        topic.name[0] = '\0';
        topic.publisherName[0] = '\0';
    }
    for (uint32_t i = 0U; i < cfg.topics.size(); ++i) {
        const auto& spec = cfg.topics[i];
        auto& td = state.popo.topics[i];
        td.active = 1U;
        td.configured = 1U;
        td.topicId = state.popo.nextTopicId++;
        td.allocationKind = PayloadPoolKind::SPECIALIZED;
        td.publisherCount = 0U;
        td.subscriberCount = 0U;
        for (auto& slot : td.subscriberSlots) {
            slot = INVALID_SUBSCRIBER_SLOT;
        }
        CopyString(td.name, TOPIC_NAME_LENGTH, spec.name);
        td.publisherName[0] = '\0';

        td.specializedPoolId = INVALID_POOL_ID;
        for (uint32_t p = 0U; p < state.mepoo.nPools; ++p) {
            if (PoolNameEquals(state.mepoo.payloadPoolStates[p].name, spec.pool)) {
                td.specializedPoolId = state.mepoo.payloadPoolStates[p].poolId;
                break;
            }
        }
    }
}
} // namespace

void InitializePopoStateFromConfig(SharedState& state, const BrokerConfig& cfg) noexcept
{
    state.popo.nTopics = static_cast<uint32_t>(cfg.topics.size());
    state.popo.nextTopicId = 1U;
    state.popo.nextPublisherId = 1U;
    state.popo.nextSubscriberId = 1U;
    state.popo.nextServiceId = 1U;
    state.popo.nextClientId = 1U;
    state.popo.nextServerId = 1U;
    state.popo.nextWaitsetId = 1U;
    state.popo.defaultMaxHeldPerSubscriber = cfg.broker.defaultMaxHeldPerSubscriber;
    InitializeWaitsets(state);
    InitializePubSubPorts(state);
    InitializeServices(state);
    InitializeRpcPorts(state);
    InitializeTopics(state, cfg);
}

} // namespace dma_broker
