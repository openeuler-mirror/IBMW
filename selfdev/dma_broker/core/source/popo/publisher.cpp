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

#include "dma_broker/popo/publisher.h"
#include "dma_broker/internal/kernel/backend.h"

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/memory/payload_transfer_session.h"
#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"
#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"
#include "dma_broker/internal/popo/ports/publisher_port_data.h"
#include "dma_broker/internal/popo/ports/publisher_port_user.h"

#include <memory>

namespace dma_broker {

class Publisher::Impl {
public:
    Impl(Runtime* runtime, std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager,
         const RegistrationResult& registration, const std::string& topic) noexcept
        : memory_(registration.shmName, std::move(payloadPoolMappingManager)),
          sender_(memory_),
          runtimeId_(registration.runtimeId),
          publisherId_(registration.publisherId),
          publisherSlot_(registration.publisherSlot),
          topicId_(registration.id),
          port_(sender_, ResolvePort(), publisherSlot_, runtimeId_, publisherId_, topicId_)
    {
        (void)topic;
        auto mappings = memory_.GetPayloadPoolMappingManager();
        if (registration.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM) {
            if (!runtime || !mappings) {
                error_ = "external memory publisher requires a Runtime-aware constructor";
                return;
            }
            if (!mappings->EnsurePoolMapped(*runtime, registration, error_)) {
                return;
            }
        }
        if (!memory_.IsValid()) {
            error_ = memory_.Error();
            return;
        }
        if (!mappings) {
            error_ = "publisher payload mappings are unavailable";
            return;
        }
        payloadTransferSession_ = mappings->CreatePayloadTransferSession(
            registration.payloadMemoryDomain, registration.sharingMethod, registration.deviceId, error_);
        if (!payloadTransferSession_ || !payloadTransferSession_->IsValid()) {
            if (error_.empty() && payloadTransferSession_) {
                error_ = payloadTransferSession_->Error();
            }
            return;
        }
        if (!port_.IsValid()) {
            error_ = "broker returned invalid publisher registration data";
            return;
        }
        if (memory_.KernelManaged()) {
            try {
                kernel_ = std::make_unique<KernelPublisher>(memory_, *ResolvePort());
            } catch (const std::exception& e) {
                error_ = e.what();
            }
        }
    }

    PublisherPortData* ResolvePort() noexcept
    {
        if (runtimeId_ == INVALID_RUNTIME_ID || publisherId_ == INVALID_PUBLISHER_ID || publisherId_ == 0U ||
            publisherSlot_ == INVALID_PUBLISHER_SLOT || publisherSlot_ >= MAX_PUBLISHERS || topicId_ == 0U ||
            !memory_.IsValid()) {
            return nullptr;
        }
        auto* state = memory_.State();
        if (!state) {
            return nullptr;
        }
        return &state->popo.publisherPorts[publisherSlot_];
    }

    bool IsValid() const noexcept { return error_.empty(); }

    const std::string& Error() const noexcept { return error_; }

    PublisherLoanResult LoanChunk(const ChunkSettings& settings) noexcept
    {
        if (!IsValid()) {
            return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
        }
        return kernel_ ? kernel_->GetLoan(settings) : port_.LoanChunk(settings);
    }

    bool Write(const PublisherLoanResult& loan, const void* source, uint32_t bytes, std::string& error) noexcept
    {
        if (!IsValid() || loan.error != PublisherLoanError::OK || !loan.chunk || !loan.payload.HasPayloadAddress() ||
            !source || bytes > loan.payload.capacityBytes) {
            error = "invalid publisher payload copy";
            return false;
        }
        return payloadTransferSession_->Write(loan.payload, source, bytes, error);
    }

    bool CancelLoan(ChunkHeader& chunk) noexcept
    {
        return IsValid() && (kernel_ ? kernel_->Cancel(chunk) : port_.CancelLoan(chunk));
    }

    bool PublishChunk(ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept
    {
        if (!IsValid()) {
            return false;
        }
        return kernel_ ? kernel_->Publish(chunk, payloadSize, sequence)
                       : port_.PublishChunk(chunk, payloadSize, sequence);
    }

private:
    MemoryManager memory_;
    std::unique_ptr<PayloadTransferSession> payloadTransferSession_;
    ChunkSender sender_;
    uint32_t runtimeId_{INVALID_RUNTIME_ID};
    uint32_t publisherId_{INVALID_PUBLISHER_ID};
    uint32_t publisherSlot_{INVALID_PUBLISHER_SLOT};
    uint32_t topicId_{0U};
    PublisherPortUser port_;
    std::string error_;
    std::unique_ptr<KernelPublisher> kernel_;
};

Publisher::Publisher(const RegistrationResult& registration, const std::string& topic) noexcept
    : impl_(std::make_unique<Impl>(nullptr, nullptr, registration, topic))
{}

Publisher::Publisher(Runtime& runtime, const RegistrationResult& registration, const std::string& topic) noexcept
    : impl_(std::make_unique<Impl>(&runtime, runtime.GetPayloadPoolMappingManager(), registration, topic))
{}

Publisher::~Publisher() noexcept = default;
Publisher::Publisher(Publisher&&) noexcept = default;
Publisher& Publisher::operator=(Publisher&&) noexcept = default;

bool Publisher::IsValid() const noexcept
{
    return impl_ && impl_->IsValid();
}

const std::string& Publisher::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->Error() : empty;
}

PublisherLoanResult Publisher::LoanChunk(const ChunkSettings& settings) noexcept
{
    return impl_ ? impl_->LoanChunk(settings) : PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
}

bool Publisher::Write(const PublisherLoanResult& loan, const void* source, uint32_t bytes, std::string& error) noexcept
{
    return impl_ && impl_->Write(loan, source, bytes, error);
}

bool Publisher::CancelLoan(ChunkHeader& chunk) noexcept
{
    return impl_ && impl_->CancelLoan(chunk);
}

bool Publisher::PublishChunk(ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept
{
    return impl_ && impl_->PublishChunk(chunk, payloadSize, sequence);
}

} // namespace dma_broker
