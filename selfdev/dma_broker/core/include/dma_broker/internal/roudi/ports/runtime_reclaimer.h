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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_RUNTIME_RECLAIMER_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_RUNTIME_RECLAIMER_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/ports/publisher_registry.h"
#include "dma_broker/internal/roudi/ports/subscriber_registry.h"
#include "dma_broker/internal/roudi/ports/topic_registry.h"
#include "dma_broker/internal/popo/waitset/wait_set_data.h"

#include <cstdint>

namespace dma_broker {

// Runtime/subscriber cleanup helper. Keeps reclaim paths out of PortRegistry's
// registration/matching facade.
class RuntimeReclaimer {
public:
    RuntimeReclaimer(MemoryManager& memory, TopicRegistry& topics, PublisherRegistry& publishers,
                     SubscriberRegistry& subscribers) noexcept;

    bool UnregisterSubscriber(uint32_t runtimeId, uint32_t subscriberId, uint32_t& freedChunks) noexcept;
    uint32_t ReclaimSubscriber(uint32_t subscriberId, bool ownerRuntimeDead = false) noexcept;
    uint32_t ReclaimRuntime(uint32_t runtimeId) noexcept;

private:
    WaitSetData* FindWaitSetLocked(SharedState* state, uint32_t waitsetId) noexcept;
    void DetachSubscriberFromWaitSetLocked(SharedState* state, SubscriberPortData& queue) noexcept;
    void ResetWaitSetLocked(SharedState* state, WaitSetData& waitset) noexcept;

    MemoryManager& memory_;
    TopicRegistry& topics_;
    PublisherRegistry& publishers_;
    SubscriberRegistry& subscribers_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_RUNTIME_RECLAIMER_HPP
