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

#ifndef DMA_BROKER_MEPOO_PAYLOAD_POOL_STATUS_HPP
#define DMA_BROKER_MEPOO_PAYLOAD_POOL_STATUS_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_memory_domain.h"
#include "dma_broker/mepoo/payload_memory_sharing_method.h"

#include <cstdint>

namespace dma_broker {
// Runtime usage snapshot for one fixed-size payload pool.
struct PayloadPoolStatus {
    uint32_t usedChunks{0U};
    uint32_t minFreeChunks{0U};
    uint32_t chunkCount{0U};
    uint32_t chunkSize{0U};
    uint32_t payloadCapacity{0U};
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
    uint32_t deviceId{INVALID_DEVICE_ID};
};

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_PAYLOAD_POOL_STATUS_HPP
