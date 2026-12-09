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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_TRANSFER_SESSION_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_TRANSFER_SESSION_HPP

#include "dma_broker/internal/memory/payload_transfer_session.h"

#include <cstdint>
#include <memory>

namespace dma_broker {

class CannProcessContext;

class CannHbmPayloadTransferSession final : public PayloadTransferSession {
public:
    CannHbmPayloadTransferSession(std::shared_ptr<CannProcessContext> processContext, uint32_t deviceId) noexcept;
    ~CannHbmPayloadTransferSession() noexcept override;

    bool IsValid() const noexcept override;
    const std::string& Error() const noexcept override;
    PayloadMemoryDomain GetPayloadMemoryDomain() const noexcept override;
    bool Write(const PayloadMemoryInfo& payloadDestination, const void* hostSource, size_t bytes,
               std::string& outputError) noexcept override;
    bool Read(void* hostDestination, size_t hostCapacity, const PayloadMemoryInfo& payloadSource, size_t bytes,
              std::string& outputError) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CANN_HBM_PAYLOAD_TRANSFER_SESSION_HPP
