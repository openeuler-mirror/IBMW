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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CPU_SHM_PAYLOAD_POOL_CONNECTOR_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CPU_SHM_PAYLOAD_POOL_CONNECTOR_HPP

#include "dma_broker/internal/memory/payload_pool_connector.h"

namespace dma_broker {

class CpuShmPayloadPoolConnector final : public PayloadPoolConnector {
public:
    PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept override;
    std::unique_ptr<PayloadPoolMapping> ConnectPayloadPool(const PayloadPoolConnectionRequest& request,
                                                           std::string& error) noexcept override;
    std::unique_ptr<PayloadTransferSession> CreatePayloadTransferSession(PayloadMemoryDomain payloadMemoryDomain,
                                                                         uint32_t deviceId,
                                                                         std::string& error) noexcept override;
    void DisconnectAll() noexcept override;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CPU_SHM_PAYLOAD_POOL_CONNECTOR_HPP
