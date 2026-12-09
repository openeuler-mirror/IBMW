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

#ifndef DMA_BROKER_MEPOO_PAYLOAD_MEMORY_SHARING_METHOD_HPP
#define DMA_BROKER_MEPOO_PAYLOAD_MEMORY_SHARING_METHOD_HPP

#include <cstdint>

namespace dma_broker {

// Identifies how a payload pool is allocated and shared between processes.
// Numeric values are part of the control-plane protocol and must remain stable.
enum class PayloadMemorySharingMethod : uint32_t {
    NONE = 0U,
    CANN_IPC = 1U,
    DEVMM_P2P = 2U,
    POSIX_SHM = 3U,
};

inline const char* PayloadMemorySharingMethodName(PayloadMemorySharingMethod sharingMethod) noexcept
{
    switch (sharingMethod) {
        case PayloadMemorySharingMethod::NONE:
            return "none";
        case PayloadMemorySharingMethod::CANN_IPC:
            return "cann";
        case PayloadMemorySharingMethod::DEVMM_P2P:
            return "devmm_p2p";
        case PayloadMemorySharingMethod::POSIX_SHM:
            return "posix_shm";
    }
    return "unknown";
}

} // namespace dma_broker

#endif // DMA_BROKER_MEPOO_PAYLOAD_MEMORY_SHARING_METHOD_HPP
