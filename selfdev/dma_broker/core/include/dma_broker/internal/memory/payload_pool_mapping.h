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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"
#include "dma_broker/mepoo/payload_memory_domain.h"
#include "dma_broker/mepoo/payload_memory_info.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace dma_broker {

struct PayloadPoolMappingConfig {
    uint32_t poolId{INVALID_POOL_ID};
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t chunkCount{0U};
    uint32_t alignment{0U};
    uint64_t payloadCapacity{0U};
    uint64_t payloadStrideBytes{0U};
    uint64_t poolSizeBytes{0U};

    bool HasValidLayout() const noexcept
    {
        return poolId != INVALID_POOL_ID && chunkCount != 0U && alignment != 0U && payloadCapacity != 0U &&
               payloadStrideBytes >= payloadCapacity &&
               payloadStrideBytes <= std::numeric_limits<uint64_t>::max() / chunkCount &&
               poolSizeBytes >= payloadStrideBytes * static_cast<uint64_t>(chunkCount);
    }
};

// Process-local payload mapping. Control headers, queues and reference counts
// remain in the shared control segment and are intentionally not part of this API.
class PayloadPoolMapping {
public:
    explicit PayloadPoolMapping(PayloadPoolMappingConfig config) noexcept : config_(config) {}
    virtual ~PayloadPoolMapping() noexcept = default;

    PayloadPoolMapping(const PayloadPoolMapping&) = delete;
    PayloadPoolMapping& operator=(const PayloadPoolMapping&) = delete;

    const PayloadPoolMappingConfig& Config() const noexcept { return config_; }

    virtual bool Map(const PayloadPoolAccess& access, std::string& error) noexcept = 0;
    virtual void Unmap() noexcept = 0;
    virtual bool IsReady() const noexcept = 0;
    virtual PayloadMemoryInfo GetPayloadMemoryInfoByChunkId(uint32_t chunkId) const noexcept = 0;
    virtual bool TryGetChunkIdByPayloadAddress(const void* payload, uint32_t& chunkId) const noexcept = 0;

private:
    PayloadPoolMappingConfig config_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_POOL_MAPPING_HPP
