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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_HPP

#include "dma_broker/mepoo/payload_pool_descriptor.h"

#include <cstdint>
#include <string>

namespace dma_broker {

// Broker-side owner of one payload storage technology. Implementations create
// and destroy the actual storage while MemoryManager owns chunk control data.
class PayloadPoolProvider {
public:
    virtual ~PayloadPoolProvider() noexcept = default;

    virtual PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept = 0;
    virtual bool CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                            std::string& error) noexcept = 0;
    virtual bool GrantProcessAccess(uint32_t poolId, int32_t processId, std::string& error) noexcept = 0;
    virtual bool GetPoolAccessToken(uint32_t poolId, std::string& accessToken, std::string& error) const noexcept = 0;
    virtual void DestroyPool(uint32_t poolId) noexcept = 0;
    virtual void* OwnerAddress(uint32_t) const noexcept { return nullptr; }
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_PROVIDER_HPP
