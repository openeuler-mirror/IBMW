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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_USER_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_USER_HPP

#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"

#include <cstdint>

namespace dma_broker {

struct SubscriberPortData;

// Subscriber-side port facade. It owns the subscriber queue/held-list
// interaction through ChunkReceiver.
class SubscriberPortUser {
public:
    SubscriberPortUser(ChunkReceiver& receiver, SubscriberPortData* port, uint32_t subscriberId) noexcept;

    SubscriberTakeResult TryGet() noexcept;
    bool Release(const ChunkRef& ref) noexcept;
    bool Release(const void* payload) noexcept;
    bool HasData() noexcept;
    bool IsValid() const noexcept;

private:
    ChunkReceiver& receiver_;
    SubscriberPortData* port_{nullptr};
    uint32_t subscriberId_{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_USER_HPP
