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

#ifndef DMA_BROKER_MEPOO_CHUNK_REF_HPP
#define DMA_BROKER_MEPOO_CHUNK_REF_HPP

#include "dma_broker/constants.h"

#include <cstdint>

namespace dma_broker {
// Cross-process handle to a single chunk. managementId is the
// iceoryx-style handle into the ChunkManagement table. poolId/chunkId stay
// for the transition period so diagnostics, DMA tickets, and existing tests
// can still name the physical slot directly.
struct ChunkRef {
    ChunkRef() noexcept = default;

    ChunkRef(uint32_t initialManagementId, uint32_t initialPoolId, uint32_t initialChunkId, uint32_t initialPayloadSize,
             uint64_t sequenceNumber) noexcept
        : managementId(initialManagementId),
          poolId(initialPoolId),
          chunkId(initialChunkId),
          payloadSize(initialPayloadSize),
          sequence(sequenceNumber)
    {}

    uint32_t managementId{INVALID_CHUNK_MANAGEMENT_ID};
    uint32_t poolId{INVALID_POOL_ID};
    uint32_t chunkId{INVALID_CHUNK_ID};
    uint32_t payloadSize{0U};
    uint64_t sequence{0U};

    // Lightweight latency probe fields. Each subscriber queue stores its own
    // ChunkRef copy, so these timestamps can describe the per-subscriber
    // fanout path without touching the shared ChunkHeader.
    uint64_t queuePushNs{0U};
    uint64_t waitsetNotifyNs{0U};
    uint64_t generation{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_CHUNK_REF_HPP
