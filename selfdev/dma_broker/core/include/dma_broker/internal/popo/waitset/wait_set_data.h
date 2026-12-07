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

#ifndef DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_DATA_HPP

#include "dma_broker/constants.h"

#include <semaphore.h>

#include <atomic>
#include <cstdint>

namespace dma_broker {

enum class WaitSetAttachmentKind : uint8_t {
    NONE = 0U,
    SUBSCRIBER_HAS_DATA = 1U,
    USER_TRIGGER = 2U,
    SERVER_HAS_REQUEST = 3U,
    CLIENT_HAS_RESPONSE = 4U,
};

// Shared-memory waitset state. This is intentionally much smaller than
// iceoryx's generic trigger/callback model, but it supports both subscriber
// data notifications and process-local user triggers used by rmw guard
// conditions.
struct WaitSetData {
    std::atomic<uint32_t> active{0U};
    std::atomic<uint32_t> waitsetId{INVALID_WAITSET_ID};
    uint32_t ownerRuntimeId{INVALID_RUNTIME_ID};

    sem_t notify{};

    std::atomic<uint32_t> waiterCount{0U};
    std::atomic<uint8_t> activeNotifications[MAX_WAITSET_ATTACHMENTS]{};
    std::atomic<uint8_t> attachmentKinds[MAX_WAITSET_ATTACHMENTS]{};
    std::atomic<uint32_t> attachmentIds[MAX_WAITSET_ATTACHMENTS]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_DATA_HPP
