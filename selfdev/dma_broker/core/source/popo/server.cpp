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

#include "dma_broker/popo/server.h"

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/building_blocks/rpc_chunk_receiver.h"
#include "dma_broker/internal/popo/building_blocks/rpc_chunk_sender.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/ports/server_port_data.h"
#include "dma_broker/internal/popo/rpc_header.h"
#include "dma_broker/roudi/introspection_types.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace dma_broker {
namespace {
class SenderOperationGuard {
public:
    SenderOperationGuard(ServerPortData& port, uint32_t expectedId, uint32_t expectedGeneration) noexcept
        : port_(port), expectedId_(expectedId), expectedGeneration_(expectedGeneration)
    {
        if (!Matches()) {
            return;
        }
        port_.senderOperations.fetch_add(1U, std::memory_order_acq_rel);
        if (!Matches()) {
            port_.senderOperations.fetch_sub(1U, std::memory_order_acq_rel);
            return;
        }
        valid_ = true;
    }

    ~SenderOperationGuard() noexcept
    {
        if (valid_) {
            port_.senderOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    bool Valid() const noexcept { return valid_; }

private:
    bool Matches() const noexcept
    {
        return IsRpcPortActive(port_.lifecycle) && port_.serverId.load(std::memory_order_acquire) == expectedId_ &&
               port_.generation.load(std::memory_order_acquire) == expectedGeneration_;
    }

    ServerPortData& port_;
    uint32_t expectedId_{INVALID_SERVER_ID};
    uint32_t expectedGeneration_{0U};
    bool valid_{false};
};

bool ValidClientGid(const std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid) noexcept
{
    return gid[0] == 'D' && gid[1] == 'M' && gid[2] == 'A' && gid[3] == 'B' && gid[4] == 1U &&
           gid[5] == static_cast<uint8_t>(EndpointKind::CLIENT);
}

uint32_t ClientSlotFromGid(const std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid) noexcept
{
    return static_cast<uint32_t>(gid[6]) | (static_cast<uint32_t>(gid[7]) << 8U);
}

uint32_t ClientIdFromGid(const std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid) noexcept
{
    return static_cast<uint32_t>(gid[16]) | (static_cast<uint32_t>(gid[17]) << 8U) |
           (static_cast<uint32_t>(gid[18]) << 16U) | (static_cast<uint32_t>(gid[19]) << 24U);
}
} // namespace

class Server::Impl {
public:
    explicit Impl(const RegistrationResult& registration) noexcept
        : memory_(registration.shmName),
          sender_(memory_),
          receiver_(memory_),
          runtimeId_(registration.runtimeId),
          serverId_(registration.serverId),
          serverSlot_(registration.serverSlot),
          serviceId_(registration.serviceId)
    {
        if (!memory_.IsValid()) {
            error_ = memory_.Error();
            return;
        }
        if (runtimeId_ == INVALID_RUNTIME_ID || runtimeId_ == 0U || serverId_ == INVALID_SERVER_ID || serverId_ == 0U ||
            serverSlot_ >= MAX_SERVERS || serviceId_ == INVALID_SERVICE_ID) {
            error_ = "broker returned invalid server registration data";
            return;
        }
        auto* state = memory_.State();
        port_ = state ? &state->popo.serverPorts[serverSlot_] : nullptr;
        if (!port_ || !IsRpcPortActive(port_->lifecycle) ||
            port_->serverId.load(std::memory_order_acquire) != serverId_ || port_->ownerRuntimeId != runtimeId_ ||
            port_->serviceId != serviceId_) {
            port_ = nullptr;
            error_ = "dma_broker server port does not match registration";
            return;
        }
        generation_ = port_->generation.load(std::memory_order_acquire);
        if (generation_ == 0U) {
            port_ = nullptr;
            error_ = "dma_broker server port has invalid generation";
        }
    }

    bool IsValid() const noexcept { return error_.empty() && port_; }

    const std::string& Error() const noexcept { return error_; }

    RpcTakeResult TryTakeRequest() noexcept
    {
        return IsValid() ? receiver_.TryGet(ReceiverContext()) : RpcTakeResult{SubscriberTakeError::NOT_REGISTERED};
    }

    bool ReleaseRequest(const ChunkRef& ref) noexcept { return IsValid() && receiver_.Release(ReceiverContext(), ref); }

    RpcSendError SendResponse(const RpcRequestId& requestId, const void* payload, uint32_t payloadSize) noexcept
    {
        auto* state = memory_.State();
        if (!IsCurrent() || !state) {
            return RpcSendError::NOT_REGISTERED;
        }
        SenderOperationGuard senderOperation{*port_, serverId_, generation_};
        if (!senderOperation.Valid()) {
            return RpcSendError::NOT_REGISTERED;
        }
        if (!ValidClientGid(requestId.clientGid)) {
            return RpcSendError::STALE_TARGET;
        }
        const uint32_t clientSlot = ClientSlotFromGid(requestId.clientGid);
        const uint32_t clientId = ClientIdFromGid(requestId.clientGid);
        if (clientSlot >= MAX_CLIENTS || clientId == INVALID_CLIENT_ID || clientId == 0U) {
            return RpcSendError::STALE_TARGET;
        }
        auto& client = state->popo.clientPorts[clientSlot];
        const uint32_t clientGeneration = client.generation.load(std::memory_order_acquire);
        if (!IsRpcPortActive(client.lifecycle) || client.clientId.load(std::memory_order_acquire) != clientId ||
            clientGeneration == 0U || client.serviceId != serviceId_ ||
            !std::equal(requestId.clientGid.begin(), requestId.clientGid.end(), std::begin(client.endpointGid))) {
            return RpcSendError::STALE_TARGET;
        }

        RpcHeader header{};
        header.messageKind = static_cast<uint16_t>(RpcMessageKind::RESPONSE);
        header.clientId = clientId;
        header.clientSlotHint = clientSlot;
        header.sequenceId = requestId.sequenceId;
        std::copy(requestId.clientGid.begin(), requestId.clientGid.end(), std::begin(header.clientGid));

        const RpcSenderContext sender{runtimeId_, LoanOwnerKind::SERVER, serverId_, serverSlot_, serviceId_};
        const RpcReceiverTarget target{&client.responseReceiver,
                                       &client.lifecycle,
                                       &client.clientId,
                                       &client.generation,
                                       clientId,
                                       clientGeneration,
                                       WaitSetAttachmentKind::CLIENT_HAS_RESPONSE};
        return sender_.Send(sender, target, header, payload, payloadSize);
    }

    bool HasRequest() noexcept { return IsValid() && receiver_.HasData(ReceiverContext()); }

private:
    bool IsCurrent() const noexcept
    {
        return IsValid() && IsRpcPortActive(port_->lifecycle) &&
               port_->serverId.load(std::memory_order_acquire) == serverId_ &&
               port_->generation.load(std::memory_order_acquire) == generation_;
    }

    RpcReceiverContext ReceiverContext() noexcept
    {
        return RpcReceiverContext{&port_->requestReceiver,
                                  &port_->lifecycle,
                                  &port_->serverId,
                                  &port_->generation,
                                  serverId_,
                                  RpcMessageKind::REQUEST,
                                  WaitSetAttachmentKind::SERVER_HAS_REQUEST};
    }

    MemoryManager memory_;
    RpcChunkSender sender_;
    RpcChunkReceiver receiver_;
    uint32_t runtimeId_{INVALID_RUNTIME_ID};
    uint32_t serverId_{INVALID_SERVER_ID};
    uint32_t serverSlot_{INVALID_SERVER_SLOT};
    uint32_t serviceId_{INVALID_SERVICE_ID};
    uint32_t generation_{0U};
    ServerPortData* port_{nullptr};
    std::string error_;
};

Server::Server(const RegistrationResult& registration) noexcept : impl_(std::make_unique<Impl>(registration)) {}

Server::~Server() noexcept = default;
Server::Server(Server&&) noexcept = default;
Server& Server::operator=(Server&&) noexcept = default;

bool Server::IsValid() const noexcept
{
    return impl_ && impl_->IsValid();
}

const std::string& Server::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->Error() : empty;
}

RpcTakeResult Server::TryTakeRequest() noexcept
{
    return impl_ ? impl_->TryTakeRequest() : RpcTakeResult{SubscriberTakeError::NOT_REGISTERED};
}

bool Server::ReleaseRequest(const ChunkRef& ref) noexcept
{
    return impl_ && impl_->ReleaseRequest(ref);
}

RpcSendError Server::SendResponse(const RpcRequestId& requestId, const void* payload, uint32_t payloadSize) noexcept
{
    return impl_ ? impl_->SendResponse(requestId, payload, payloadSize) : RpcSendError::NOT_REGISTERED;
}

bool Server::HasRequest() noexcept
{
    return impl_ && impl_->HasRequest();
}

} // namespace dma_broker
