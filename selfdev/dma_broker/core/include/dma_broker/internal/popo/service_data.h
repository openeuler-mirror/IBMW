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

#ifndef DMA_BROKER_INTERNAL_POPO_SERVICE_DATA_HPP
#define DMA_BROKER_INTERNAL_POPO_SERVICE_DATA_HPP

#include "dma_broker/constants.h"
#include "dma_broker/runtime/registration_types.h"

#include <atomic>
#include <cstdint>

namespace dma_broker {

struct ServiceData {
    std::atomic<uint32_t> active{0U};
    std::atomic<uint32_t> generation{0U};
    uint32_t serviceId{INVALID_SERVICE_ID};
    uint32_t domainId{0U};
    ServiceDescription description{};

    uint32_t serverId{INVALID_SERVER_ID};
    uint32_t serverSlot{INVALID_SERVER_SLOT};
    uint32_t serverGeneration{0U};

    uint32_t clientCount{0U};
    uint32_t clientIds[MAX_CLIENTS_PER_SERVICE]{};
    uint32_t clientSlots[MAX_CLIENTS_PER_SERVICE]{};
    uint32_t clientGenerations[MAX_CLIENTS_PER_SERVICE]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_SERVICE_DATA_HPP
