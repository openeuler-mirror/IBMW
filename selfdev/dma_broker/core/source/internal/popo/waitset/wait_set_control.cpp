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

#include "dma_broker/internal/popo/waitset/wait_set_control.h"

#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/ports/server_port_data.h"

#include <semaphore.h>

#include <atomic>

namespace dma_broker {
namespace {
constexpr uint8_t KindToStorage(WaitSetAttachmentKind kind) noexcept
{
    return static_cast<uint8_t>(kind);
}

WaitSetAttachmentKind KindFromStorage(uint8_t kind) noexcept
{
    switch (static_cast<WaitSetAttachmentKind>(kind)) {
        case WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA:
            return WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA;
        case WaitSetAttachmentKind::USER_TRIGGER:
            return WaitSetAttachmentKind::USER_TRIGGER;
        case WaitSetAttachmentKind::SERVER_HAS_REQUEST:
            return WaitSetAttachmentKind::SERVER_HAS_REQUEST;
        case WaitSetAttachmentKind::CLIENT_HAS_RESPONSE:
            return WaitSetAttachmentKind::CLIENT_HAS_RESPONSE;
        case WaitSetAttachmentKind::NONE:
        default:
            return WaitSetAttachmentKind::NONE;
    }
}

SubscriberPortData* FindSubscriberPort(SharedState* state, uint32_t subscriberId) noexcept
{
    for (auto& port : state->popo.subscriberPorts) {
        if (IsSubscriberPortActive(port.lifecycle) &&
            port.subscriberId.load(std::memory_order_acquire) == subscriberId) {
            return &port;
        }
    }
    return nullptr;
}

ServerPortData* FindServerPort(SharedState* state, uint32_t serverId) noexcept
{
    for (auto& port : state->popo.serverPorts) {
        if (IsRpcPortActive(port.lifecycle) && port.serverId.load(std::memory_order_acquire) == serverId) {
            return &port;
        }
    }
    return nullptr;
}

ClientPortData* FindClientPort(SharedState* state, uint32_t clientId) noexcept
{
    for (auto& port : state->popo.clientPorts) {
        if (IsRpcPortActive(port.lifecycle) && port.clientId.load(std::memory_order_acquire) == clientId) {
            return &port;
        }
    }
    return nullptr;
}

template <typename Receiver>
bool AttachReceiver(WaitSetData& waitset, Receiver& receiver, WaitSetAttachmentKind kind, uint32_t endpointId,
                    uint32_t waitsetId, uint32_t waitsetSlot, uint32_t index) noexcept
{
    const auto existingKind = KindFromStorage(waitset.attachmentKinds[index].load(std::memory_order_acquire));
    const uint32_t existingId = waitset.attachmentIds[index].load(std::memory_order_acquire);
    if (existingKind != WaitSetAttachmentKind::NONE && (existingKind != kind || existingId != endpointId)) {
        return false;
    }

    const uint64_t requestedBinding = PackWaitSetBinding(waitsetId, waitsetSlot, index);
    const uint64_t existingBinding = receiver.waitsetBinding.load(std::memory_order_acquire);
    if (requestedBinding == NO_WAITSET_BINDING ||
        (existingBinding != NO_WAITSET_BINDING && existingBinding != requestedBinding)) {
        return false;
    }

    waitset.attachmentIds[index].store(endpointId, std::memory_order_release);
    waitset.attachmentKinds[index].store(KindToStorage(kind), std::memory_order_release);
    waitset.activeNotifications[index].store(0U, std::memory_order_release);
    receiver.waitsetBinding.store(requestedBinding, std::memory_order_release);
    if (!receiver.chunkQueue.Empty()) {
        waitset.activeNotifications[index].store(1U, std::memory_order_release);
        sem_post(&waitset.notify);
    }
    return true;
}

void DrainSemaphore(sem_t& semaphore) noexcept
{
    while (sem_trywait(&semaphore) == 0) {
    }
}
} // namespace

WaitSetControl::WaitSetControl(MemoryManager& memory) noexcept : memory_(memory) {}

bool WaitSetControl::Allocate(uint32_t ownerRuntimeId, uint32_t& waitsetId, uint32_t& waitsetSlot,
                              std::string& error) noexcept
{
    auto* state = memory_.State();
    if (!state) {
        error = "shared memory state is null";
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    for (uint32_t slot = 0U; slot < MAX_WAITSETS; ++slot) {
        auto& waitset = state->popo.waitsets[slot];
        if (waitset.active.load(std::memory_order_acquire) != 0U) {
            continue;
        }

        waitsetId = state->popo.nextWaitsetId++;
        if (state->popo.nextWaitsetId == INVALID_WAITSET_ID || state->popo.nextWaitsetId == 0U) {
            state->popo.nextWaitsetId = 1U;
        }
        waitset.waitsetId.store(waitsetId, std::memory_order_release);
        waitset.ownerRuntimeId = ownerRuntimeId;
        waitset.waiterCount.store(0U, std::memory_order_release);
        waitsetSlot = slot;
        for (uint32_t i = 0U; i < MAX_WAITSET_ATTACHMENTS; ++i) {
            waitset.attachmentIds[i].store(0U, std::memory_order_release);
            waitset.attachmentKinds[i].store(KindToStorage(WaitSetAttachmentKind::NONE), std::memory_order_release);
            waitset.activeNotifications[i].store(0U, std::memory_order_release);
        }
        DrainSemaphore(waitset.notify);
        waitset.active.store(1U, std::memory_order_release);
        pthread_mutex_unlock(&state->mutex);
        return true;
    }
    pthread_mutex_unlock(&state->mutex);
    error = "no free waitset slot";
    return false;
}

bool WaitSetControl::AttachSubscriber(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t subscriberId,
                                      uint32_t index) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS || subscriberId == 0U ||
        index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    auto* queue = FindSubscriberPort(state, subscriberId);
    if (!waitset || !queue) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }
    const bool attached = AttachReceiver(*waitset, *queue, WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA, subscriberId,
                                         waitsetId, waitsetSlot, index);
    pthread_mutex_unlock(&state->mutex);
    return attached;
}

bool WaitSetControl::AttachServer(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t serverId, uint32_t index) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS || serverId == INVALID_SERVER_ID ||
        serverId == 0U || index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    auto* server = FindServerPort(state, serverId);
    const bool attached = waitset && server &&
                          AttachReceiver(*waitset, server->requestReceiver, WaitSetAttachmentKind::SERVER_HAS_REQUEST,
                                         serverId, waitsetId, waitsetSlot, index);
    pthread_mutex_unlock(&state->mutex);
    return attached;
}

bool WaitSetControl::AttachClient(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t clientId, uint32_t index) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS || clientId == INVALID_CLIENT_ID ||
        clientId == 0U || index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }
    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    auto* client = FindClientPort(state, clientId);
    const bool attached = waitset && client &&
                          AttachReceiver(*waitset, client->responseReceiver, WaitSetAttachmentKind::CLIENT_HAS_RESPONSE,
                                         clientId, waitsetId, waitsetSlot, index);
    pthread_mutex_unlock(&state->mutex);
    return attached;
}

bool WaitSetControl::AttachUserTrigger(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId,
                                       uint32_t index) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS || triggerId == 0U ||
        index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }

    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    if (!waitset) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }

    const auto existingKind = KindFromStorage(waitset->attachmentKinds[index].load(std::memory_order_acquire));
    const uint32_t existingId = waitset->attachmentIds[index].load(std::memory_order_acquire);
    if (existingKind != WaitSetAttachmentKind::NONE &&
        (existingKind != WaitSetAttachmentKind::USER_TRIGGER || existingId != triggerId)) {
        pthread_mutex_unlock(&state->mutex);
        return false;
    }

    waitset->attachmentIds[index].store(triggerId, std::memory_order_release);
    waitset->attachmentKinds[index].store(KindToStorage(WaitSetAttachmentKind::USER_TRIGGER),
                                          std::memory_order_release);
    waitset->activeNotifications[index].store(0U, std::memory_order_release);
    pthread_mutex_unlock(&state->mutex);
    return true;
}

bool WaitSetControl::TriggerUserNotification(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId,
                                             uint32_t index) noexcept
{
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    if (!waitset || triggerId == 0U || index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }
    const auto kind = KindFromStorage(waitset->attachmentKinds[index].load(std::memory_order_acquire));
    const uint32_t id = waitset->attachmentIds[index].load(std::memory_order_acquire);
    if (kind != WaitSetAttachmentKind::USER_TRIGGER || id != triggerId) {
        return false;
    }
    waitset->activeNotifications[index].store(1U, std::memory_order_release);
    uint32_t posts = waitset->waiterCount.load(std::memory_order_acquire);
    if (posts == 0U) {
        posts = 1U;
    }
    if (posts > MAX_WAITSET_ATTACHMENTS) {
        posts = MAX_WAITSET_ATTACHMENTS;
    }
    for (uint32_t i = 0U; i < posts; ++i) {
        sem_post(&waitset->notify);
    }
    return true;
}

bool WaitSetControl::ConsumeUserNotification(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId,
                                             uint32_t index) noexcept
{
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    if (!waitset || triggerId == 0U || index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }
    const auto kind = KindFromStorage(waitset->attachmentKinds[index].load(std::memory_order_acquire));
    const uint32_t id = waitset->attachmentIds[index].load(std::memory_order_acquire);
    if (kind != WaitSetAttachmentKind::USER_TRIGGER || id != triggerId) {
        return false;
    }
    return waitset->activeNotifications[index].exchange(0U, std::memory_order_acq_rel) != 0U;
}

namespace {
std::atomic<uint64_t>* EndpointWaitSetBinding(SharedState* state, WaitSetAttachmentKind kind,
                                              uint32_t endpointId) noexcept
{
    if (endpointId == 0U) {
        return nullptr;
    }
    switch (kind) {
        case WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA: {
            auto* queue = FindSubscriberPort(state, endpointId);
            return queue ? &queue->waitsetBinding : nullptr;
        }
        case WaitSetAttachmentKind::SERVER_HAS_REQUEST: {
            auto* server = FindServerPort(state, endpointId);
            return server ? &server->requestReceiver.waitsetBinding : nullptr;
        }
        case WaitSetAttachmentKind::CLIENT_HAS_RESPONSE: {
            auto* client = FindClientPort(state, endpointId);
            return client ? &client->responseReceiver.waitsetBinding : nullptr;
        }
        default:
            return nullptr;
    }
}
} // namespace

void WaitSetControl::DetachAll(uint32_t waitsetId, uint32_t waitsetSlot) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS) {
        return;
    }

    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    if (!waitset) {
        pthread_mutex_unlock(&state->mutex);
        return;
    }

    for (uint32_t i = 0U; i < MAX_WAITSET_ATTACHMENTS; ++i) {
        const auto kind = KindFromStorage(waitset->attachmentKinds[i].load(std::memory_order_acquire));
        const uint32_t endpointId = waitset->attachmentIds[i].load(std::memory_order_acquire);
        if (auto* binding = EndpointWaitSetBinding(state, kind, endpointId)) {
            uint64_t observedBinding = PackWaitSetBinding(waitsetId, waitsetSlot, i);
            (void)binding->compare_exchange_strong(observedBinding, NO_WAITSET_BINDING, std::memory_order_acq_rel,
                                                   std::memory_order_acquire);
        }
        // Even if the endpoint disappeared, the waitset still owns this slot.
        waitset->attachmentIds[i].store(0U, std::memory_order_release);
        waitset->attachmentKinds[i].store(KindToStorage(WaitSetAttachmentKind::NONE), std::memory_order_release);
        waitset->activeNotifications[i].store(0U, std::memory_order_release);
    }
    DrainSemaphore(waitset->notify);
    pthread_mutex_unlock(&state->mutex);
}

void WaitSetControl::Release(uint32_t& waitsetId, uint32_t& waitsetSlot) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetId == INVALID_WAITSET_ID) {
        return;
    }

    DetachAll(waitsetId, waitsetSlot);

    pthread_mutex_lock(&state->mutex);
    auto* waitset = CurrentWaitSet(waitsetId, waitsetSlot);
    if (waitset) {
        waitset->active.store(0U, std::memory_order_release);
        waitset->waitsetId.store(INVALID_WAITSET_ID, std::memory_order_release);
        waitset->ownerRuntimeId = INVALID_RUNTIME_ID;
        waitset->waiterCount.store(0U, std::memory_order_release);
        DrainSemaphore(waitset->notify);
    }
    pthread_mutex_unlock(&state->mutex);
    waitsetId = INVALID_WAITSET_ID;
    waitsetSlot = INVALID_WAITSET_SLOT;
}

WaitSetData* WaitSetControl::CurrentWaitSet(uint32_t waitsetId, uint32_t waitsetSlot) noexcept
{
    auto* state = memory_.State();
    if (!state || waitsetSlot >= MAX_WAITSETS) {
        return nullptr;
    }
    auto* waitset = &state->popo.waitsets[waitsetSlot];
    if (waitset->active.load(std::memory_order_acquire) == 0U ||
        waitset->waitsetId.load(std::memory_order_acquire) != waitsetId) {
        return nullptr;
    }
    return waitset;
}

const WaitSetData* WaitSetControl::CurrentWaitSet(uint32_t waitsetId, uint32_t waitsetSlot) const noexcept
{
    const auto* state = memory_.State();
    if (!state || waitsetSlot >= MAX_WAITSETS) {
        return nullptr;
    }
    const auto* waitset = &state->popo.waitsets[waitsetSlot];
    if (waitset->active.load(std::memory_order_acquire) == 0U ||
        waitset->waitsetId.load(std::memory_order_acquire) != waitsetId) {
        return nullptr;
    }
    return waitset;
}

} // namespace dma_broker
