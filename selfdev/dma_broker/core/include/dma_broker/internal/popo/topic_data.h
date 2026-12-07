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

#ifndef DMA_BROKER_INTERNAL_POPO_TOPIC_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_TOPIC_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_kind.h"

#include <cstdint>

namespace dma_broker {

// Specialized topics are loaded from config and persist for the broker lifetime.
// General topics are created on endpoint registration and recycled after their
// final publisher and subscriber disappear.
struct TopicData {
    uint32_t active{0U};
    uint32_t configured{0U};
    uint32_t topicId{0U};
    PayloadPoolKind allocationKind{PayloadPoolKind::GENERAL};
    uint32_t specializedPoolId{INVALID_POOL_ID};
    uint32_t publisherCount{0U};
    // RouDi-maintained list of pre-matched subscriber queue slots. Publisher
    // processes mmap the same SharedState and fan out by reading these indices.
    uint32_t subscriberCount{0U};
    uint32_t subscriberSlots[MAX_SUBSCRIBERS_PER_TOPIC]{};
    char name[TOPIC_NAME_LENGTH]{};
    char publisherName[PROCESS_NAME_LENGTH]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_TOPIC_DATA_HPP
