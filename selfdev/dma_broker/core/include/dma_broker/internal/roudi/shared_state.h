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

#ifndef DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_HPP
#define DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/mepoo/mepoo_state.h"
#include "dma_broker/internal/popo/popo_state.h"
#include "dma_broker/mepoo/chunk_header.h"

#include <pthread.h>

#include <atomic>
#include <cstdint>

namespace dma_broker {
// Compile-time guarantees that the cross-process atomics used in the shm
// layout are lock-free on this build. Without this, an unlucky port to a
// platform where std::atomic<u32/u64> degrades to a hidden mutex would
// silently break cross-process visibility. Asserting here (not in any one
// header) keeps the check in the file that pulls every atomic-bearing
// type together - SharedState.
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "ChunkManagement::ref_count must be lock-free for cross-process atomic access");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "PayloadPoolState / SubscriberPortData 64-bit metrics must be lock-free for cross-process atomic access");

// Root of the shm segment laid out by MemoryManager::layoutMepooFromConfig
// and the RouDi shared-state initializer.
// Chunk headers, management, ports, queues, and waitsets live in this control
// segment. CPU payloads are mapped from one payload-only POSIX SHM object per
// pool; NPU payloads live in HBM.
//
// total_shm_size is set by the broker at create-time so consumers can
// verify they mmap'd the right amount (catches the "config changed since
// last broker startup" failure mode).
struct SharedState {
    uint32_t magic{0U};
    uint32_t version{0U};
    uint64_t totalShmSize{0U};

    pthread_mutex_t mutex{};

    MepooState mepoo{};
    PopoState popo{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_HPP
