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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_REGISTRY_HPP

#include "dma_broker/internal/memory/payload_pool_provider.h"
#include "dma_broker/roudi/roudi_config.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dma_broker {

class PayloadPoolProviderRegistry {
public:
    PayloadPoolProviderRegistry() noexcept = default;
    ~PayloadPoolProviderRegistry() noexcept;

    PayloadPoolProviderRegistry(const PayloadPoolProviderRegistry&) = delete;
    PayloadPoolProviderRegistry& operator=(const PayloadPoolProviderRegistry&) = delete;

    bool RegisterProvider(std::unique_ptr<PayloadPoolProvider> provider, std::string& error) noexcept;
    bool ValidateConfiguredProviders(const BrokerConfig& config, std::string& error) const noexcept;

    bool CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                    std::string& error) noexcept;
    bool GrantProcessAccess(PayloadMemorySharingMethod sharingMethod, uint32_t poolId, int32_t processId,
                            std::string& error) noexcept;
    bool GetPoolAccessToken(PayloadMemorySharingMethod sharingMethod, uint32_t poolId, std::string& accessToken,
                            std::string& error) const noexcept;

    bool HasProvider(PayloadMemorySharingMethod sharingMethod) const noexcept;
    void DestroyPools() noexcept;
    void* OwnerAddress(PayloadMemorySharingMethod method, uint32_t poolId) const noexcept;
    void PreservePools() noexcept;

private:
    struct Entry {
        PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
        std::unique_ptr<PayloadPoolProvider> provider;
    };

    struct CreatedPool {
        PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
        uint32_t poolId{INVALID_POOL_ID};
    };

    Entry* FindEntry(PayloadMemorySharingMethod sharingMethod) noexcept;
    const Entry* FindEntry(PayloadMemorySharingMethod sharingMethod) const noexcept;
    static bool ValidateDescriptor(const PayloadPoolCreateInfo& createInfo, const PayloadPoolDescriptor& descriptor,
                                   std::string& error) noexcept;

    std::vector<Entry> entries_;
    std::vector<CreatedPool> createdPools_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_REGISTRY_HPP
