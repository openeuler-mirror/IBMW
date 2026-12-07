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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_SERVER_PORT_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_SERVER_PORT_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/ports/rpc_receiver_data.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

struct ServerPortData {
    std::atomic<uint32_t> lifecycle{static_cast<uint32_t>(RpcPortLifecycle::FREE)};
    std::atomic<uint32_t> generation{0U};
    std::atomic<uint32_t> serverId{INVALID_SERVER_ID};
    uint32_t ownerRuntimeId{INVALID_RUNTIME_ID};
    uint32_t ownerNodeId{INVALID_NODE_ID};
    uint32_t serviceId{INVALID_SERVICE_ID};
    uint8_t endpointGid[ENDPOINT_GID_LENGTH]{};

    std::atomic<uint32_t> senderOperations{0U};
    std::atomic<uint8_t> offering{0U};

    RpcReceiverData requestReceiver{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_SERVER_PORT_DATA_HPP
