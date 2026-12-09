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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_MANAGER_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_MANAGER_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/memory/payload_pool_mapping.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace dma_broker {

class PayloadTransferSession;
class PayloadPoolConnectorRegistry;
class Runtime;
struct RegistrationResult;

// Runtime-owned manager for process-local payload pool mappings. Setup is
// serialized, while per-message mapping lookup is an acquire-only load.
class PayloadPoolMappingManager {
public:
    PayloadPoolMappingManager() noexcept;
    ~PayloadPoolMappingManager() noexcept;

    PayloadPoolMappingManager(const PayloadPoolMappingManager&) = delete;
    PayloadPoolMappingManager& operator=(const PayloadPoolMappingManager&) = delete;

    bool EnsureCpuPoolMapped(const std::string& controlShmName, const PayloadPoolMappingConfig& config,
                             std::string& error) noexcept;
    bool EnsurePoolMapped(Runtime& runtime, const RegistrationResult& registration, std::string& error) noexcept;

    PayloadPoolMapping* GetPoolMapping(uint32_t poolId) noexcept;
    const PayloadPoolMapping* GetPoolMapping(uint32_t poolId) const noexcept;

    std::unique_ptr<PayloadTransferSession> CreatePayloadTransferSession(PayloadMemoryDomain payloadMemoryDomain,
                                                                         PayloadMemorySharingMethod sharingMethod,
                                                                         uint32_t deviceId,
                                                                         std::string& error) noexcept;

    void UnmapAll() noexcept;

private:
    static bool SameConfig(const PayloadPoolMappingConfig& lhs, const PayloadPoolMappingConfig& rhs) noexcept;
    bool BindControlSegment(const std::string& controlShmName, std::string& error) noexcept;
    bool InstallMapping(std::unique_ptr<PayloadPoolMapping> mapping, std::string& error) noexcept;

    mutable std::mutex setupMutex_;
    std::string controlShmName_;
    std::unique_ptr<PayloadPoolConnectorRegistry> connectorRegistry_;
    std::array<std::unique_ptr<PayloadPoolMapping>, MAX_POOLS> ownedMappings_{};
    std::array<std::atomic<PayloadPoolMapping*>, MAX_POOLS> readyMappings_{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_MANAGER_HPP
