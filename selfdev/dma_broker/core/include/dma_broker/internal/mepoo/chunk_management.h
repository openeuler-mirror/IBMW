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

#ifndef DMA_BROKER_INTERNAL_MEPOO_CHUNK_MANAGEMENT_HPP
#define DMA_BROKER_INTERNAL_MEPOO_CHUNK_MANAGEMENT_HPP

#include "dma_broker/constants.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

// State machine for one chunk slot in a pool.
//   FREE          - available for loanChunk()
//   LOAN_RESERVED - removed from the free-list, owner/header fields are being published
//   DMA_IN_FLIGHT - loaned to a publisher, awaiting DMA completion + publish
//   PUBLISHING    - publisher owns publish transition and is writing publish metadata
//   QUEUED        - published, referenced by one or more subscriber queues
enum class ChunkState : uint32_t { FREE = 0U, LOAN_RESERVED = 1U, DMA_IN_FLIGHT = 2U, PUBLISHING = 3U, QUEUED = 4U };

enum class LoanOwnerKind : uint32_t {
    NONE = 0U,
    PUBLISHER = 1U,
    CLIENT = 2U,
    SERVER = 3U,
};

// Iceoryx-inspired lifecycle object for a chunk slot. ChunkHeader describes
// the data; ChunkManagement owns the state/ref-count needed to recycle it.
struct ChunkManagement {
    uint32_t managementId{INVALID_CHUNK_MANAGEMENT_ID};
    uint32_t poolId{INVALID_POOL_ID};
    uint32_t chunkId{INVALID_CHUNK_ID};
    uint32_t nextFreeChunkId{INVALID_CHUNK_ID};
    std::atomic<uint32_t> loanOwnerRuntimeId{INVALID_RUNTIME_ID};
    std::atomic<uint32_t> loanOwnerKind{static_cast<uint32_t>(LoanOwnerKind::NONE)};
    std::atomic<uint32_t> loanOwnerEndpointId{UINT32_MAX};
    std::atomic<uint32_t> loanOwnerEndpointSlot{UINT32_MAX};
    std::atomic<uint32_t> state{static_cast<uint32_t>(ChunkState::FREE)};
    std::atomic<uint32_t> refCount{0U};
    std::atomic<uint32_t> publishHoldActive{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_CHUNK_MANAGEMENT_HPP
