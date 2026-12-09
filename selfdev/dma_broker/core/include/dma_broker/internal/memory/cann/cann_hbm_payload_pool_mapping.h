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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_MAPPING_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_MAPPING_HPP

#include "dma_broker/internal/memory/payload_pool_mapping.h"

#include <memory>

namespace dma_broker {

class CannProcessContext;

class CannHbmPayloadPoolMapping final : public PayloadPoolMapping {
public:
    CannHbmPayloadPoolMapping(PayloadPoolMappingConfig config,
                              std::shared_ptr<CannProcessContext> processContext) noexcept;
    ~CannHbmPayloadPoolMapping() noexcept override;

    bool Map(const PayloadPoolAccess& access, std::string& error) noexcept override;
    void Unmap() noexcept override;
    bool IsReady() const noexcept override;
    PayloadMemoryInfo GetPayloadMemoryInfoByChunkId(uint32_t chunkId) const noexcept override;
    bool TryGetChunkIdByPayloadAddress(const void* payload, uint32_t& chunkId) const noexcept override;

private:
    bool ConfigIsValid() const noexcept;
    bool AccessMatchesConfig(const PayloadPoolAccess& access, std::string& error) const noexcept;

    std::shared_ptr<CannProcessContext> processContext_;
    PayloadPoolAccess access_{};
    void* deviceBase_{nullptr};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_POOL_MAPPING_HPP
