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

#ifndef DMA_BROKER_MEPOO_PAYLOAD_MEMORY_DOMAIN_HPP
#define DMA_BROKER_MEPOO_PAYLOAD_MEMORY_DOMAIN_HPP

#include <cstdint>

namespace dma_broker {

enum class PayloadMemoryDomain : uint32_t {
    CPU_SHM = 0U,
    NPU_HBM = 1U,
};

inline const char* PayloadMemoryDomainName(PayloadMemoryDomain domain) noexcept
{
    switch (domain) {
        case PayloadMemoryDomain::CPU_SHM:
            return "cpu_shm";
        case PayloadMemoryDomain::NPU_HBM:
            return "npu_hbm";
    }
    return "unknown";
}

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_PAYLOAD_MEMORY_DOMAIN_HPP
