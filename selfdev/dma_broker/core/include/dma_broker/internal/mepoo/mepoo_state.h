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

#ifndef DMA_BROKER_INTERNAL_MEPOO_MEPOO_STATE_HPP
#define DMA_BROKER_INTERNAL_MEPOO_MEPOO_STATE_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/mepoo/chunk_management.h"
#include "dma_broker/mepoo/chunk_header.h"
#include "dma_broker/mepoo/payload_pool_state.h"

#include <cstdint>

namespace dma_broker {

struct alignas(64) ChunkHeaderSlot {
    ChunkHeader header{};
};

// Shared-memory state owned by the mepoo layer. It deliberately contains
// only pool/chunk lifecycle data; topic matching and subscriber queues live
// in PopoState.
struct MepooState {
    uint32_t nPools{0U};
    uint32_t generalPoolCount{0U};
    uint32_t allowLargerPoolFallback{0U};
    uint32_t reservedMepooState{0U};
    uint32_t generalPoolIds[MAX_POOLS]{};

    PayloadPoolState payloadPoolStates[MAX_POOLS]{};
    ChunkManagement chunkManagement[MAX_TOTAL_CHUNKS]{};
    ChunkHeaderSlot chunkHeaders[MAX_TOTAL_CHUNKS]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_MEPOO_STATE_HPP
