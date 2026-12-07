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

#ifndef DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_TRANSFER_SESSION_HPP
#define DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_TRANSFER_SESSION_HPP

#include "dma_broker/mepoo/payload_memory_domain.h"
#include "dma_broker/mepoo/payload_memory_info.h"

#include <cstddef>
#include <string>

namespace dma_broker {

// Per-endpoint payload transfer state. Pool mappings are shared by the process;
// stream/event state stays private to one Publisher or Subscriber.
class PayloadTransferSession {
public:
    virtual ~PayloadTransferSession() noexcept = default;

    PayloadTransferSession(const PayloadTransferSession&) = delete;
    PayloadTransferSession& operator=(const PayloadTransferSession&) = delete;

    virtual bool IsValid() const noexcept = 0;
    virtual const std::string& Error() const noexcept = 0;
    virtual PayloadMemoryDomain GetPayloadMemoryDomain() const noexcept = 0;
    virtual bool Write(const PayloadMemoryInfo& payloadDestination, const void* hostSource, size_t bytes,
                       std::string& error) noexcept = 0;
    virtual bool Read(void* hostDestination, size_t hostCapacity, const PayloadMemoryInfo& payloadSource, size_t bytes,
                      std::string& error) noexcept = 0;

protected:
    PayloadTransferSession() noexcept = default;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_PAYLOAD_TRANSFER_SESSION_HPP
