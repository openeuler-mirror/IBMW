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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_HPP

#include "dma_broker/internal/memory/payload_pool_mapping.h"
#include "dma_broker/mepoo/payload_memory_sharing_method.h"

#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

class PayloadTransferSession;
class Runtime;

// Describes one process-side payload pool connection. CPU SHM connections use
// control_shm_name; device-memory connections use runtime for broker access.
struct PayloadPoolConnectionRequest {
    Runtime* runtime{nullptr};
    std::string controlShmName;
    PayloadPoolMappingConfig config{};
};

// Creates process-local mappings and endpoint access sessions for one payload
// sharing technology. Implementations are built into dma_broker.
class PayloadPoolConnector {
public:
    virtual ~PayloadPoolConnector() noexcept = default;

    PayloadPoolConnector(const PayloadPoolConnector&) = delete;
    PayloadPoolConnector& operator=(const PayloadPoolConnector&) = delete;

    virtual PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept = 0;
    virtual std::unique_ptr<PayloadPoolMapping> ConnectPayloadPool(const PayloadPoolConnectionRequest& request,
                                                                   std::string& error) noexcept = 0;
    virtual std::unique_ptr<PayloadTransferSession> CreatePayloadTransferSession(
        PayloadMemoryDomain payloadMemoryDomain, uint32_t deviceId, std::string& error) noexcept = 0;
    virtual void DisconnectAll() noexcept = 0;

protected:
    PayloadPoolConnector() noexcept = default;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_CONNECTOR_HPP
