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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_REGISTRY_HPP

#include "dma_broker/internal/memory/payload_pool_connector.h"

#include <memory>
#include <string>

namespace dma_broker {

// Owns the built-in CPU SHM and CANN HBM connectors and dispatches requests by
// sharing method. This is an internal registry, not a dynamic plugin loader.
class PayloadPoolConnectorRegistry {
public:
    PayloadPoolConnectorRegistry() noexcept;
    ~PayloadPoolConnectorRegistry() noexcept;

    PayloadPoolConnectorRegistry(const PayloadPoolConnectorRegistry&) = delete;
    PayloadPoolConnectorRegistry& operator=(const PayloadPoolConnectorRegistry&) = delete;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    std::unique_ptr<PayloadPoolMapping> ConnectPayloadPool(PayloadMemorySharingMethod sharingMethod,
                                                           const PayloadPoolConnectionRequest& request,
                                                           std::string& error) noexcept;
    std::unique_ptr<PayloadTransferSession> CreatePayloadTransferSession(PayloadMemoryDomain payloadMemoryDomain,
                                                                         PayloadMemorySharingMethod sharingMethod,
                                                                         uint32_t deviceId,
                                                                         std::string& error) noexcept;
    void DisconnectAll() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_REGISTRY_HPP
