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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_PROVIDER_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_PROVIDER_HPP

#include "dma_broker/internal/memory/payload_pool_provider.h"

#include <memory>

namespace dma_broker {

class CannHbmPayloadPoolProvider final : public PayloadPoolProvider {
public:
    CannHbmPayloadPoolProvider() noexcept;
    ~CannHbmPayloadPoolProvider() noexcept override;

    CannHbmPayloadPoolProvider(const CannHbmPayloadPoolProvider&) = delete;
    CannHbmPayloadPoolProvider& operator=(const CannHbmPayloadPoolProvider&) = delete;

    PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept override;
    bool CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                    std::string& error) noexcept override;
    bool GrantProcessAccess(uint32_t poolId, int32_t processId, std::string& error) noexcept override;
    bool GetPoolAccessToken(uint32_t poolId, std::string& accessToken, std::string& error) const noexcept override;
    void DestroyPool(uint32_t poolId) noexcept override;
    void* OwnerAddress(uint32_t poolId) const noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_PROVIDER_HPP
