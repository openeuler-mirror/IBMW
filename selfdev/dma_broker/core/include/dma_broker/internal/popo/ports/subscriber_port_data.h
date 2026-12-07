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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/popo/ports/subscriber_chunk_queue.h"
#include "dma_broker/internal/popo/ports/used_chunk_list.h"
#include "dma_broker/internal/popo/waitset/wait_set_binding.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

enum class SubscriberPortLifecycle : uint32_t {
    FREE = 0U,
    ACTIVE = 1U,
    CLOSING = 2U,
};

inline bool IsSubscriberPortActive(const std::atomic<uint32_t>& lifecycle) noexcept
{
    return lifecycle.load(std::memory_order_acquire) == static_cast<uint32_t>(SubscriberPortLifecycle::ACTIVE);
}

struct SubscriberPortData {
    std::atomic<uint32_t> lifecycle{static_cast<uint32_t>(SubscriberPortLifecycle::FREE)};
    std::atomic<uint32_t> generation{0U};
    std::atomic<uint32_t> subscriberId{0U};
    uint32_t ownerRuntimeId{INVALID_RUNTIME_ID};
    char topicName[TOPIC_NAME_LENGTH]{};

    SubscriberChunkQueue chunkQueue{};
    UsedChunkList usedChunks{};
    uint32_t maxHeld{1U};
    uint32_t queueCapacity{SUBSCRIBER_QUEUE_CAPACITY};

    // One coherent queue-to-waitset binding. Zero means detached.
    std::atomic<uint64_t> waitsetBinding{NO_WAITSET_BINDING};

    // Used only to let orderly unregister wait for an in-progress take or
    // release. Runtime-death cleanup can ignore a stale value.
    std::atomic<uint32_t> receiverOperations{0U};

    std::atomic<uint32_t> userHeld{0U};
    std::atomic<uint64_t> overlimitTakeDrops{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_PORT_DATA_HPP
