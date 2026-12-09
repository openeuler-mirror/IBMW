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

#ifndef DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_CONTROL_HPP
#define DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_CONTROL_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/waitset/wait_set_data.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// Control-plane helper for WaitSet shared-memory lifecycle. The public WaitSet
// keeps the wait/notification data path, while this helper owns slot allocation
// and subscriber attach/detach bookkeeping.
class WaitSetControl {
public:
    explicit WaitSetControl(MemoryManager& memory) noexcept;

    bool Allocate(uint32_t ownerRuntimeId, uint32_t& waitsetId, uint32_t& waitsetSlot, std::string& error) noexcept;
    bool AttachSubscriber(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t subscriberId, uint32_t index) noexcept;
    bool AttachServer(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t serverId, uint32_t index) noexcept;
    bool AttachClient(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t clientId, uint32_t index) noexcept;
    bool AttachUserTrigger(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId, uint32_t index) noexcept;
    bool TriggerUserNotification(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId, uint32_t index) noexcept;
    bool ConsumeUserNotification(uint32_t waitsetId, uint32_t waitsetSlot, uint32_t triggerId, uint32_t index) noexcept;
    void DetachAll(uint32_t waitsetId, uint32_t waitsetSlot) noexcept;
    void Release(uint32_t& waitsetId, uint32_t& waitsetSlot) noexcept;

    WaitSetData* CurrentWaitSet(uint32_t waitsetId, uint32_t waitsetSlot) noexcept;
    const WaitSetData* CurrentWaitSet(uint32_t waitsetId, uint32_t waitsetSlot) const noexcept;

private:
    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_CONTROL_HPP
