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

#ifndef DMA_BROKER_MEPOO_CHUNK_HEADER_HPP
#define DMA_BROKER_MEPOO_CHUNK_HEADER_HPP

#include "dma_broker/constants.h"

#include <cstdint>

namespace dma_broker {

// Per-chunk control header. It is intentionally separate from payload memory.
struct ChunkHeader {
    // Fixed chunk attributes. These values do not change when the physical
    // chunk is reused for another publication.
    uint32_t poolId{INVALID_POOL_ID};
    uint32_t chunkId{INVALID_CHUNK_ID};
    uint32_t payloadCapacity{0U};

    // Dynamic publication attributes. A general-pool chunk may carry a
    // different topic and payload each time it is loaned.
    uint32_t topicId{0U};
    uint32_t payloadSize{0U};
    uint64_t sequence{0U};

    // Publish/fanout latency probe timestamps.
    uint64_t timestampNs{0U};
    uint64_t fanoutBeginNs{0U};
    uint64_t fanoutEndNs{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_CHUNK_HEADER_HPP
