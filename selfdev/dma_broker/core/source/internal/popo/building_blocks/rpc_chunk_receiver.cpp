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

#include "dma_broker/internal/popo/building_blocks/rpc_chunk_receiver.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace dma_broker {
namespace {
class ReceiverOperationGuard {
public:
    explicit ReceiverOperationGuard(const RpcReceiverContext& context) noexcept : context_(context)
    {
        if (!context.receiver || !context.lifecycle || !context.endpointId || !context.generation ||
            context.expectedId == UINT32_MAX ||
            context.lifecycle->load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) ||
            context.endpointId->load(std::memory_order_acquire) != context.expectedId) {
            return;
        }
        context.receiver->receiverOperations.fetch_add(1U, std::memory_order_acq_rel);
        if (context.lifecycle->load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) ||
            context.endpointId->load(std::memory_order_acquire) != context.expectedId) {
            context.receiver->receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
            return;
        }
        generation_ = context.generation->load(std::memory_order_acquire);
        valid_ = generation_ != 0U;
        if (!valid_) {
            context.receiver->receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    ~ReceiverOperationGuard() noexcept
    {
        if (valid_) {
            context_.receiver->receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    bool Valid() const noexcept { return valid_; }

    uint32_t Generation() const noexcept { return generation_; }

private:
    RpcReceiverContext context_{};
    uint32_t generation_{0U};
    bool valid_{false};
};
} // namespace

RpcChunkReceiver::RpcChunkReceiver(MemoryManager& memory) noexcept : memory_(memory), waitsetNotifier_(memory) {}

RpcTakeResult RpcChunkReceiver::TryGet(const RpcReceiverContext& context) noexcept
{
    ReceiverOperationGuard operation{context};
    if (!operation.Valid()) {
        return RpcTakeResult{SubscriberTakeError::NOT_REGISTERED};
    }
    auto& receiver = *context.receiver;
    if (receiver.usedChunks.Full()) {
        return RpcTakeResult{SubscriberTakeError::TOO_MANY_CHUNKS_HELD};
    }

    ChunkRef ref{};
    if (!receiver.chunkQueue.TryPop(ref)) {
        return RpcTakeResult{SubscriberTakeError::TIMEOUT};
    }
    receiver.queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
    waitsetNotifier_.ResetIfQueueDrained(receiver, context.waitsetKind, context.expectedId);

    const auto* rawPayload = memory_.Payload(ref);
    if (!rawPayload || ref.payloadSize < sizeof(RpcHeader)) {
        memory_.ReleaseRef(ref);
        return RpcTakeResult{SubscriberTakeError::MALFORMED_DATA};
    }
    RpcHeader header{};
    std::memcpy(&header, rawPayload, sizeof(header));
    if (header.version != RPC_HEADER_VERSION ||
        header.messageKind != static_cast<uint16_t>(context.expectedMessageKind) ||
        header.clientId == INVALID_CLIENT_ID) {
        memory_.ReleaseRef(ref);
        return RpcTakeResult{SubscriberTakeError::MALFORMED_DATA};
    }
    if (!receiver.usedChunks.Insert(ref, operation.Generation())) {
        memory_.ReleaseRef(ref);
        return RpcTakeResult{SubscriberTakeError::TOO_MANY_CHUNKS_HELD};
    }

    receiver.userHeld.store(receiver.usedChunks.Size(), std::memory_order_release);
    RpcTakeResult result{};
    result.error = SubscriberTakeError::OK;
    result.ref = ref;
    std::copy(std::begin(header.clientGid), std::end(header.clientGid), result.requestId.clientGid.begin());
    result.requestId.sequenceId = header.sequenceId;
    result.payload = rawPayload + sizeof(RpcHeader);
    result.payloadSize = ref.payloadSize - static_cast<uint32_t>(sizeof(RpcHeader));
    return result;
}

bool RpcChunkReceiver::Release(const RpcReceiverContext& context, const ChunkRef& ref) noexcept
{
    ReceiverOperationGuard operation{context};
    if (!operation.Valid() || !context.receiver->usedChunks.Remove(ref, operation.Generation())) {
        return false;
    }
    context.receiver->userHeld.store(context.receiver->usedChunks.Size(), std::memory_order_release);
    return memory_.ReleaseRef(ref);
}

bool RpcChunkReceiver::HasData(const RpcReceiverContext& context) noexcept
{
    return context.receiver && context.lifecycle && context.endpointId &&
           context.lifecycle->load(std::memory_order_acquire) == static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) &&
           context.endpointId->load(std::memory_order_acquire) == context.expectedId &&
           !context.receiver->chunkQueue.Empty();
}

uint32_t RpcChunkReceiver::Reclaim(RpcReceiverData& receiver) noexcept
{
    uint32_t freedChunks = 0U;
    auto releaseOne = [this, &freedChunks](const ChunkRef& ref) {
        bool wasFreed = false;
        memory_.ReleaseRefWithPoolLock(ref, true, wasFreed);
        if (wasFreed) {
            ++freedChunks;
        }
    };
    ChunkRef ref{};
    while (receiver.chunkQueue.TryPop(ref)) {
        releaseOne(ref);
    }
    receiver.usedChunks.ReclaimAll([&releaseOne](uint32_t managementId) {
        ChunkRef held{};
        held.managementId = managementId;
        releaseOne(held);
    });
    receiver.chunkQueue.Reset();
    receiver.usedChunks.Reset(1U);
    receiver.waitsetBinding.store(NO_WAITSET_BINDING, std::memory_order_release);
    receiver.producerOperations.store(0U, std::memory_order_relaxed);
    receiver.receiverOperations.store(0U, std::memory_order_relaxed);
    receiver.queuedCount.store(0U, std::memory_order_relaxed);
    receiver.userHeld.store(0U, std::memory_order_relaxed);
    receiver.queueCapacity = RPC_QUEUE_CAPACITY;
    receiver.maxHeld = 1U;
    return freedChunks;
}

} // namespace dma_broker
