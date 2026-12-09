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

#ifndef DMA_BROKER_MEPOO_PAYLOAD_POOL_STATE_HPP
#define DMA_BROKER_MEPOO_PAYLOAD_POOL_STATE_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_memory_domain.h"
#include "dma_broker/mepoo/payload_memory_sharing_method.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"
#include "dma_broker/mepoo/payload_pool_kind.h"

#include <pthread.h>

#include <atomic>
#include <cstdint>

namespace dma_broker {
// Shared runtime state for one payload pool. region_offset is measured in
// bytes from SharedState* and resolves chunk i's control header as
//   (uint8_t*)shared_state + region_offset + i * chunk_size
// Payload is resolved independently as a process-local pool mapping plus
// i * payload_stride_bytes. CPU pools use POSIX SHM; NPU pools use HBM.
//
// All counters are std::atomic so STATUS reads them lock-free; lock-free-ness
// is asserted at compile time in shared_state.h.
struct PayloadPoolState {
    uint32_t poolId{0U};
    PayloadPoolKind kind{PayloadPoolKind::GENERAL};
    uint32_t chunkSize{0U}; // control-header stride
    uint32_t chunkCount{0U};
    uint32_t payloadCapacity{0U};      // bytes available to the user inside one chunk
    uint32_t managementStartIndex{0U}; // first ChunkManagement entry for this pool
    uint32_t reservedMepoo{0U};
    uint64_t regionOffset{0U}; // SharedState base + region_offset = first chunk
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t payloadDescriptorId{INVALID_PAYLOAD_POOL_DESCRIPTOR_ID};
    uint32_t alignment{0U};
    uint32_t reservedPayload{0U};
    uint32_t kernelPoolId{0U};
    uint64_t payloadStrideBytes{0U};
    uint64_t payloadPoolSizeBytes{0U};
    char name[POOL_NAME_LENGTH]{};

    // LoFFLi-style free-list head. The high 32 bits are an ABA counter and the
    // low 32 bits are the pool-local chunk_id at the head of the list.
    std::atomic<uint64_t> freeHeadAba{0U};

    // Still used by higher-level publish/reclaim critical sections. The
    // pool-local free-list itself is lock-free.
    pthread_mutex_t mutex{};

    // Live state + counters (atomic — readable lock-free).
    std::atomic<uint32_t> usedChunks{0U};
    std::atomic<uint32_t> minFree{0U}; // historical low-water (lock-free via CAS retry)
    std::atomic<uint64_t> chunksLoaned{0U};
    std::atomic<uint64_t> chunksDroppedLoanFail{0U};
    std::atomic<uint64_t> chunksDroppedQueueFull{0U};
    std::atomic<uint64_t> chunksReclaimed{0U}; // released by runtime monitor on subscriber death
};

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_PAYLOAD_POOL_STATE_HPP
