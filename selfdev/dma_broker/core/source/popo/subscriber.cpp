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

#include "dma_broker/popo/subscriber.h"
#include "dma_broker/internal/kernel/backend.h"

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/memory/payload_transfer_session.h"
#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"
#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/internal/popo/ports/subscriber_port_user.h"

#include <memory>

namespace dma_broker {

class Subscriber::Impl {
public:
    Impl(Runtime* runtime, std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager,
         const RegistrationResult& registration) noexcept
        : memory_(registration.shmName, std::move(payloadPoolMappingManager)),
          receiver_(memory_),
          subscriberId_(registration.id),
          subscriberSlot_(registration.subscriberSlot),
          port_(receiver_, ResolvePort(), subscriberId_)
    {
        auto mappings = memory_.GetPayloadPoolMappingManager();
        if (registration.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM) {
            if (!runtime || !mappings) {
                error_ = "external memory subscriber requires a Runtime-aware constructor";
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
            error_ = "subscriber payload mappings are unavailable";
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
            error_ = "broker returned invalid subscriber registration data";
        }
        if (error_.empty() && memory_.KernelManaged()) {
            try {
                kernel_ = std::make_unique<KernelSubscriber>(memory_, *ResolvePort(), registration);
            } catch (const std::exception& e) {
                error_ = e.what();
            }
        }
    }

    SubscriberPortData* ResolvePort() noexcept
    {
        if (subscriberId_ == 0U || subscriberSlot_ == INVALID_SUBSCRIBER_SLOT || subscriberSlot_ >= MAX_SUBSCRIBERS ||
            !memory_.IsValid()) {
            return nullptr;
        }
        auto* state = memory_.State();
        if (!state) {
            return nullptr;
        }
        auto& port = state->popo.subscriberPorts[subscriberSlot_];
        return &port;
    }

    bool IsValid() const noexcept { return error_.empty(); }

    const std::string& Error() const noexcept { return error_; }

    SubscriberTakeResult TryTake() noexcept
    {
        if (!IsValid()) {
            return SubscriberTakeResult{SubscriberTakeError::NOT_REGISTERED, {}};
        }
        if (kernel_) {
            return kernel_->Take();
        }
        auto result = port_.TryGet();
        if (result.error == SubscriberTakeError::OK) {
            result.payload = memory_.GetPayloadMemoryInfo(result.ref);
        }
        return result;
    }

    SubscriberTakeResult Take() noexcept { return TryTake(); }

    bool Read(void* destination, size_t destinationCapacity, const SubscriberTakeResult& take,
              std::string& error) noexcept
    {
        if (kernel_ && IsValid()) {
            return kernel_->Read(destination, destinationCapacity, take, *payloadTransferSession_, error);
        }
        if (!IsValid() || take.error != SubscriberTakeError::OK || !destination || !take.payload.HasPayloadAddress() ||
            take.ref.payloadSize > destinationCapacity || take.ref.payloadSize > take.payload.capacityBytes) {
            error = "invalid subscriber payload copy";
            return false;
        }
        return payloadTransferSession_->Read(destination, destinationCapacity, take.payload, take.ref.payloadSize,
                                             error);
    }

    bool Release(const ChunkRef& ref) noexcept
    {
        if (!IsValid()) {
            return false;
        }
        return kernel_ ? kernel_->Release(ref) : port_.Release(ref);
    }

    bool Release(const void* payload) noexcept
    {
        if (!IsValid()) {
            return false;
        }
        if (kernel_) {
            return kernel_->Release(payload);
        }
        ChunkRef ref{};
        return memory_.ResolveChunkRef(payload, ref) && Release(ref);
    }

    bool HasData() noexcept { return IsValid() && (kernel_ ? kernel_->HasData() : port_.HasData()); }

    const uint8_t* Payload(const ChunkRef& ref) const noexcept
    {
        return IsValid() ? (kernel_ ? kernel_->Payload(ref) : memory_.Payload(ref)) : nullptr;
    }

    bool IsPayloadContiguous(const ChunkRef& ref) const noexcept
    {
        return IsValid() && (kernel_ ? kernel_->IsPayloadContiguous(ref) : Payload(ref) != nullptr);
    }

    const ChunkHeader* Header(const ChunkRef& ref) const noexcept
    {
        return IsValid() ? (kernel_ ? kernel_->Header(ref) : memory_.Header(ref)) : nullptr;
    }

private:
    MemoryManager memory_;
    std::unique_ptr<PayloadTransferSession> payloadTransferSession_;
    ChunkReceiver receiver_;
    uint32_t subscriberId_{0U};
    uint32_t subscriberSlot_{INVALID_SUBSCRIBER_SLOT};
    SubscriberPortUser port_;
    std::string error_;
    std::unique_ptr<KernelSubscriber> kernel_;
};

Subscriber::Subscriber(const RegistrationResult& registration) noexcept
    : impl_(std::make_unique<Impl>(nullptr, nullptr, registration))
{}

Subscriber::Subscriber(Runtime& runtime, const RegistrationResult& registration) noexcept
    : impl_(std::make_unique<Impl>(&runtime, runtime.GetPayloadPoolMappingManager(), registration))
{}

Subscriber::~Subscriber() noexcept = default;
Subscriber::Subscriber(Subscriber&&) noexcept = default;
Subscriber& Subscriber::operator=(Subscriber&&) noexcept = default;

bool Subscriber::IsValid() const noexcept
{
    return impl_ && impl_->IsValid();
}

const std::string& Subscriber::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->Error() : empty;
}

SubscriberTakeResult Subscriber::TryTake() noexcept
{
    return impl_ ? impl_->TryTake() : SubscriberTakeResult{SubscriberTakeError::NOT_REGISTERED, {}};
}

SubscriberTakeResult Subscriber::Take() noexcept
{
    return TryTake();
}

bool Subscriber::Read(void* destination, size_t destinationCapacity, const SubscriberTakeResult& take,
                      std::string& error) noexcept
{
    return impl_ && impl_->Read(destination, destinationCapacity, take, error);
}

bool Subscriber::Release(const ChunkRef& ref) noexcept
{
    return impl_ && impl_->Release(ref);
}

bool Subscriber::Release(const void* payload) noexcept
{
    return impl_ && impl_->Release(payload);
}

bool Subscriber::HasData() noexcept
{
    return impl_ && impl_->HasData();
}

const uint8_t* Subscriber::Payload(const ChunkRef& ref) const noexcept
{
    return impl_ ? impl_->Payload(ref) : nullptr;
}

const ChunkHeader* Subscriber::Header(const ChunkRef& ref) const noexcept
{
    return impl_ ? impl_->Header(ref) : nullptr;
}

bool Subscriber::IsPayloadContiguous(const ChunkRef& ref) const noexcept
{
    return impl_ && impl_->IsPayloadContiguous(ref);
}

} // namespace dma_broker
