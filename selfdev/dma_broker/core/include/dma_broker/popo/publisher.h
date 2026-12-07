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

#ifndef DMA_BROKER_POPO_PUBLISHER_HPP
#define DMA_BROKER_POPO_PUBLISHER_HPP

#include "dma_broker/mepoo/chunk_settings.h"
#include "dma_broker/popo/publisher_loan_result.h"
#include "dma_broker/runtime/runtime.h"

#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

// Public publisher facade. External applications should use this instead of
// including internal/popo/ports/* or internal/mepoo/* directly.
class Publisher {
public:
    Publisher(const RegistrationResult& registration, const std::string& topic) noexcept;
    Publisher(Runtime& runtime, const RegistrationResult& registration, const std::string& topic) noexcept;
    ~Publisher() noexcept;

    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;
    Publisher(Publisher&&) noexcept;
    Publisher& operator=(Publisher&&) noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    PublisherLoanResult LoanChunk(const ChunkSettings& settings) noexcept;
    bool Write(const PublisherLoanResult& loan, const void* source, uint32_t bytes, std::string& error) noexcept;
    bool CancelLoan(ChunkHeader& chunk) noexcept;
    bool PublishChunk(ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_PUBLISHER_HPP
