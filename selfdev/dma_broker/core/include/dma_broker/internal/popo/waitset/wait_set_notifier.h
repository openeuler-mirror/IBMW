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

#ifndef DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_NOTIFIER_HPP
#define DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_NOTIFIER_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/internal/popo/ports/rpc_receiver_data.h"

#include <cstdint>

namespace dma_broker {

struct PreparedWaitSetNotification {
    uint64_t binding{NO_WAITSET_BINDING};
    uint64_t timestampNs{0U};

    bool Valid() const noexcept { return binding != NO_WAITSET_BINDING; }
};

// Data-path helper for HAS_DATA waitset wakeups. Subscriber queue wakeup stays
// with the queue owner; this helper only handles the optional waitset side.
class WaitSetNotifier {
public:
    explicit WaitSetNotifier(MemoryManager& memory) noexcept;

    PreparedWaitSetNotification PrepareNotification(SubscriberPortData& queue) noexcept;
    void PostPrepared(SubscriberPortData& queue, const PreparedWaitSetNotification& prepared) noexcept;
    void ResetIfQueueDrained(SubscriberPortData& queue) noexcept;

    PreparedWaitSetNotification PrepareNotification(RpcReceiverData& receiver, WaitSetAttachmentKind kind,
                                                    uint32_t endpointId) noexcept;
    void PostPrepared(RpcReceiverData& receiver, WaitSetAttachmentKind kind, uint32_t endpointId,
                      const PreparedWaitSetNotification& prepared) noexcept;
    void ResetIfQueueDrained(RpcReceiverData& receiver, WaitSetAttachmentKind kind, uint32_t endpointId) noexcept;

private:
    MemoryManager& memory_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_WAITSET_WAIT_SET_NOTIFIER_HPP
