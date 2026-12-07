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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_kind.h"

#include <pthread.h>

#include <cstdint>

namespace dma_broker {

// Publisher port ownership tracked by RouDi. The subscriber cache is maintained
// by the control plane so publish() can fan out without re-matching the topic on
// every frame, similar to a small iceoryx-style distributor.
struct PublisherPortData {
    // Protects this publisher's pre-matched subscriber distributor cache and
    // its iceoryx-style list of chunks currently loaned to the publisher.
    // publishChunk() snapshots the distributor arrays under this lock instead
    // of taking the global SharedState mutex on every frame.
    pthread_mutex_t mutex{};

    uint32_t active{0U};
    uint32_t publisherId{0U};
    uint32_t ownerRuntimeId{INVALID_RUNTIME_ID};
    uint32_t topicId{0U};
    PayloadPoolKind allocationKind{PayloadPoolKind::GENERAL};
    uint32_t specializedPoolId{INVALID_POOL_ID};
    uint32_t subscriberCount{0U};
    uint32_t subscriberSlots[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t subscriberIds[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t subscriberGenerations[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t loanedCount{0U};
    uint32_t loanedManagementIds[MAX_LOANED_CHUNKS_PER_PUBLISHER]{};
    char topicName[TOPIC_NAME_LENGTH]{};
    char publisherName[PROCESS_NAME_LENGTH]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_DATA_HPP
