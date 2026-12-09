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

#include "dma_broker/popo/client.h"

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/building_blocks/rpc_chunk_receiver.h"
#include "dma_broker/internal/popo/building_blocks/rpc_chunk_sender.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/ports/server_port_data.h"
#include "dma_broker/internal/popo/rpc_header.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace dma_broker {
namespace {
class SenderOperationGuard {
public:
    SenderOperationGuard(std::atomic<uint32_t>& lifecycle, std::atomic<uint32_t>& endpointId,
                         std::atomic<uint32_t>& generation, std::atomic<uint32_t>& operations, uint32_t expectedId,
                         uint32_t expectedGeneration) noexcept
        : lifecycle_(lifecycle),
          endpointId_(endpointId),
          generation_(generation),
          operations_(operations),
          expectedId_(expectedId),
          expectedGeneration_(expectedGeneration)
    {
        if (!Matches()) {
            return;
        }
        operations_.fetch_add(1U, std::memory_order_acq_rel);
        if (!Matches()) {
            operations_.fetch_sub(1U, std::memory_order_acq_rel);
            return;
        }
        valid_ = true;
    }

    ~SenderOperationGuard() noexcept
    {
        if (valid_) {
            operations_.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    bool Valid() const noexcept { return valid_; }

private:
    bool Matches() const noexcept
    {
        return lifecycle_.load(std::memory_order_acquire) == static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) &&
               endpointId_.load(std::memory_order_acquire) == expectedId_ &&
               generation_.load(std::memory_order_acquire) == expectedGeneration_;
    }

    std::atomic<uint32_t>& lifecycle_;
    std::atomic<uint32_t>& endpointId_;
    std::atomic<uint32_t>& generation_;
    std::atomic<uint32_t>& operations_;
    uint32_t expectedId_{INVALID_CLIENT_ID};
    uint32_t expectedGeneration_{0U};
    bool valid_{false};
};
} // namespace

class Client::Impl {
public:
    explicit Impl(const RegistrationResult& registration) noexcept
        : memory_(registration.shmName),
          sender_(memory_),
          receiver_(memory_),
          runtimeId_(registration.runtimeId),
          clientId_(registration.clientId),
          clientSlot_(registration.clientSlot),
          serviceId_(registration.serviceId)
    {
        if (!memory_.IsValid()) {
            error_ = memory_.Error();
            return;
        }
        if (runtimeId_ == INVALID_RUNTIME_ID || runtimeId_ == 0U || clientId_ == INVALID_CLIENT_ID || clientId_ == 0U ||
            clientSlot_ >= MAX_CLIENTS || serviceId_ == INVALID_SERVICE_ID) {
            error_ = "broker returned invalid client registration data";
            return;
        }
        auto* state = memory_.State();
        port_ = state ? &state->popo.clientPorts[clientSlot_] : nullptr;
        if (!port_ || !IsRpcPortActive(port_->lifecycle) ||
            port_->clientId.load(std::memory_order_acquire) != clientId_ || port_->ownerRuntimeId != runtimeId_ ||
            port_->serviceId != serviceId_) {
            port_ = nullptr;
            error_ = "dma_broker client port does not match registration";
            return;
        }
        generation_ = port_->generation.load(std::memory_order_acquire);
        if (generation_ == 0U) {
            port_ = nullptr;
            error_ = "dma_broker client port has invalid generation";
        }
    }

    bool IsValid() const noexcept { return error_.empty() && port_; }

    const std::string& Error() const noexcept { return error_; }

    bool IsServerAvailable() const noexcept
    {
        const auto* state = memory_.State();
        if (!IsCurrent() || !state) {
            return false;
        }
        const uint32_t serverId = port_->matchedServerId.load(std::memory_order_acquire);
        const uint32_t serverSlot = port_->matchedServerSlot.load(std::memory_order_acquire);
        const uint32_t serverGeneration = port_->matchedServerGeneration.load(std::memory_order_acquire);
        if (serverId == INVALID_SERVER_ID || serverSlot >= MAX_SERVERS || serverGeneration == 0U) {
            return false;
        }
        const auto& server = state->popo.serverPorts[serverSlot];
        return IsRpcPortActive(server.lifecycle) && server.serverId.load(std::memory_order_acquire) == serverId &&
               server.generation.load(std::memory_order_acquire) == serverGeneration &&
               server.offering.load(std::memory_order_acquire) != 0U;
    }

    RpcSendError SendRequest(const void* payload, uint32_t payloadSize, int64_t sequenceId) noexcept
    {
        auto* state = memory_.State();
        if (!IsCurrent() || !state) {
            return RpcSendError::NOT_REGISTERED;
        }
        SenderOperationGuard senderOperation{port_->lifecycle,        port_->clientId, port_->generation,
                                             port_->senderOperations, clientId_,       generation_};
        if (!senderOperation.Valid()) {
            return RpcSendError::NOT_REGISTERED;
        }

        const uint32_t serverId = port_->matchedServerId.load(std::memory_order_acquire);
        const uint32_t serverSlot = port_->matchedServerSlot.load(std::memory_order_acquire);
        const uint32_t serverGeneration = port_->matchedServerGeneration.load(std::memory_order_acquire);
        if (serverId == INVALID_SERVER_ID || serverSlot >= MAX_SERVERS || serverGeneration == 0U) {
            return RpcSendError::NOT_CONNECTED;
        }
        auto& server = state->popo.serverPorts[serverSlot];

        RpcHeader header{};
        header.messageKind = static_cast<uint16_t>(RpcMessageKind::REQUEST);
        header.clientId = clientId_;
        header.clientSlotHint = clientSlot_;
        header.sequenceId = sequenceId;
        std::copy(std::begin(port_->endpointGid), std::end(port_->endpointGid), std::begin(header.clientGid));

        const RpcSenderContext sender{runtimeId_, LoanOwnerKind::CLIENT, clientId_, clientSlot_, serviceId_};
        const RpcReceiverTarget target{&server.requestReceiver,
                                       &server.lifecycle,
                                       &server.serverId,
                                       &server.generation,
                                       serverId,
                                       serverGeneration,
                                       WaitSetAttachmentKind::SERVER_HAS_REQUEST};
        return sender_.Send(sender, target, header, payload, payloadSize);
    }

    RpcTakeResult TryTakeResponse() noexcept
    {
        return IsValid() ? receiver_.TryGet(ReceiverContext()) : RpcTakeResult{SubscriberTakeError::NOT_REGISTERED};
    }

    bool ReleaseResponse(const ChunkRef& ref) noexcept
    {
        return IsValid() && receiver_.Release(ReceiverContext(), ref);
    }

    bool HasResponse() noexcept { return IsValid() && receiver_.HasData(ReceiverContext()); }

private:
    bool IsCurrent() const noexcept
    {
        return IsValid() && IsRpcPortActive(port_->lifecycle) &&
               port_->clientId.load(std::memory_order_acquire) == clientId_ &&
               port_->generation.load(std::memory_order_acquire) == generation_;
    }

    RpcReceiverContext ReceiverContext() noexcept
    {
        return RpcReceiverContext{&port_->responseReceiver,
                                  &port_->lifecycle,
                                  &port_->clientId,
                                  &port_->generation,
                                  clientId_,
                                  RpcMessageKind::RESPONSE,
                                  WaitSetAttachmentKind::CLIENT_HAS_RESPONSE};
    }

    MemoryManager memory_;
    RpcChunkSender sender_;
    RpcChunkReceiver receiver_;
    uint32_t runtimeId_{INVALID_RUNTIME_ID};
    uint32_t clientId_{INVALID_CLIENT_ID};
    uint32_t clientSlot_{INVALID_CLIENT_SLOT};
    uint32_t serviceId_{INVALID_SERVICE_ID};
    uint32_t generation_{0U};
    ClientPortData* port_{nullptr};
    std::string error_;
};

Client::Client(const RegistrationResult& registration) noexcept : impl_(std::make_unique<Impl>(registration)) {}

Client::~Client() noexcept = default;
Client::Client(Client&&) noexcept = default;
Client& Client::operator=(Client&&) noexcept = default;

bool Client::IsValid() const noexcept
{
    return impl_ && impl_->IsValid();
}

const std::string& Client::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->Error() : empty;
}

bool Client::IsServerAvailable() const noexcept
{
    return impl_ && impl_->IsServerAvailable();
}

RpcSendError Client::SendRequest(const void* payload, uint32_t payloadSize, int64_t sequenceId) noexcept
{
    return impl_ ? impl_->SendRequest(payload, payloadSize, sequenceId) : RpcSendError::NOT_REGISTERED;
}

RpcTakeResult Client::TryTakeResponse() noexcept
{
    return impl_ ? impl_->TryTakeResponse() : RpcTakeResult{SubscriberTakeError::NOT_REGISTERED};
}

bool Client::ReleaseResponse(const ChunkRef& ref) noexcept
{
    return impl_ && impl_->ReleaseResponse(ref);
}

bool Client::HasResponse() noexcept
{
    return impl_ && impl_->HasResponse();
}

} // namespace dma_broker
