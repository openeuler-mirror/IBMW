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

#ifndef DMA_BROKER_MEPOO_PAYLOAD_MEMORY_INFO_HPP
#define DMA_BROKER_MEPOO_PAYLOAD_MEMORY_INFO_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_memory_domain.h"

#include <cstdint>

namespace dma_broker {

// Process-local access information for a chunk payload. The address is deliberately not
// stored in shared memory: the same CPU SHM or NPU HBM allocation can be
// mapped at a different virtual address in every process.
struct PayloadMemoryInfo {
    void* payloadAddress{nullptr};
    uint64_t capacityBytes{0U};
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    uint32_t deviceId{INVALID_DEVICE_ID};

    bool HasPayloadAddress() const noexcept { return payloadAddress != nullptr; }

    bool CanCpuAccessDirectly() const noexcept
    {
        return HasPayloadAddress() && payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM;
    }
};

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_PAYLOAD_MEMORY_INFO_HPP
