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

#ifndef DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_BINDING_HPP
#define DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_BINDING_HPP

#include "dma_broker/constants.h"

#include <cstdint>

namespace dma_broker {

struct WaitSetBinding {
    uint32_t waitsetId{INVALID_WAITSET_ID};
    uint32_t waitsetSlot{INVALID_WAITSET_SLOT};
    uint32_t waitsetIndex{INVALID_WAITSET_INDEX};

    bool Valid() const noexcept
    {
        return waitsetId != INVALID_WAITSET_ID && waitsetSlot < MAX_WAITSETS && waitsetIndex < MAX_WAITSET_ATTACHMENTS;
    }
};

constexpr uint64_t NO_WAITSET_BINDING = 0U;

inline uint64_t PackWaitSetBinding(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t waitsetIndex) noexcept
{
    if (waitsetId == 0U || waitsetId == INVALID_WAITSET_ID || waitsetSlot >= MAX_WAITSETS ||
        waitsetIndex >= MAX_WAITSET_ATTACHMENTS) {
        return NO_WAITSET_BINDING;
    }

    return static_cast<uint64_t>(waitsetId) | (static_cast<uint64_t>(waitsetSlot + 1U) << 32U) |
           (static_cast<uint64_t>(waitsetIndex + 1U) << 48U);
}

inline WaitSetBinding UnpackWaitSetBinding(uint64_t value) noexcept
{
    if (value == NO_WAITSET_BINDING) {
        return WaitSetBinding{};
    }

    const uint32_t slotStorage = static_cast<uint32_t>((value >> 32U) & UINT16_MAX);
    const uint32_t indexStorage = static_cast<uint32_t>((value >> 48U) & UINT16_MAX);
    if (slotStorage == 0U || indexStorage == 0U) {
        return WaitSetBinding{};
    }

    return WaitSetBinding{static_cast<uint32_t>(value & UINT32_MAX), slotStorage - 1U, indexStorage - 1U};
}

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_BINDING_HPP
