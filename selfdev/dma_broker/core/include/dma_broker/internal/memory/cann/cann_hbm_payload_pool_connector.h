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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_CONNECTOR_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_CONNECTOR_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/memory/payload_pool_connector.h"

#include <array>
#include <memory>

namespace dma_broker {

class CannProcessContext;

class CannHbmPayloadPoolConnector final : public PayloadPoolConnector {
public:
    PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept override;
    std::unique_ptr<PayloadPoolMapping> ConnectPayloadPool(const PayloadPoolConnectionRequest& request,
                                                           std::string& error) noexcept override;
    std::unique_ptr<PayloadTransferSession> CreatePayloadTransferSession(PayloadMemoryDomain payloadMemoryDomain,
                                                                         uint32_t deviceId,
                                                                         std::string& error) noexcept override;
    void DisconnectAll() noexcept override;

private:
    struct ContextEntry {
        uint32_t deviceId{INVALID_DEVICE_ID};
        std::shared_ptr<CannProcessContext> context;
    };

    std::shared_ptr<CannProcessContext> FindOrCreateContext(uint32_t deviceId, std::string& error) noexcept;
    std::shared_ptr<CannProcessContext> FindContext(uint32_t deviceId) const noexcept;

    std::array<ContextEntry, MAX_POOLS> contexts_{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_CONNECTOR_HPP
