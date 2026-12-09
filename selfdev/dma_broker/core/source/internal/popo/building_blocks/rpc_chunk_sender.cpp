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

#include "dma_broker/internal/popo/building_blocks/rpc_chunk_sender.h"

#include <atomic>
#include <cstring>
#include <limits>

namespace dma_broker {
namespace {
class TargetOperationGuard {
public:
    explicit TargetOperationGuard(const RpcReceiverTarget& target) noexcept : target_(target)
    {
        if (!target.receiver || !target.lifecycle || !target.endpointId || !target.generation ||
            target.expectedId == UINT32_MAX || target.expectedGeneration == 0U ||
            target.lifecycle->load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) ||
            target.endpointId->load(std::memory_order_acquire) != target.expectedId ||
            target.generation->load(std::memory_order_acquire) != target.expectedGeneration) {
            return;
        }
        target.receiver->producerOperations.fetch_add(1U, std::memory_order_acq_rel);
        if (target.lifecycle->load(std::memory_order_acquire) != static_cast<uint32_t>(RpcPortLifecycle::ACTIVE) ||
            target.endpointId->load(std::memory_order_acquire) != target.expectedId ||
            target.generation->load(std::memory_order_acquire) != target.expectedGeneration) {
            target.receiver->producerOperations.fetch_sub(1U, std::memory_order_acq_rel);
            return;
        }
        valid_ = true;
    }

    ~TargetOperationGuard() noexcept
    {
        if (valid_) {
            target_.receiver->producerOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    bool Valid() const noexcept { return valid_; }

private:
    RpcReceiverTarget target_{};
    bool valid_{false};
};

bool ReserveQueueSlot(RpcReceiverData& receiver) noexcept
{
    const uint32_t capacity = receiver.queueCapacity > RPC_QUEUE_CAPACITY ? RPC_QUEUE_CAPACITY : receiver.queueCapacity;
    uint32_t count = receiver.queuedCount.load(std::memory_order_acquire);
    while (count < capacity) {
        if (receiver.queuedCount.compare_exchange_weak(count, count + 1U, std::memory_order_acq_rel,
                                                       std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

RpcSendError FromLoanError(PublisherLoanError error) noexcept
{
    if (error == PublisherLoanError::PAYLOAD_TOO_LARGE) {
        return RpcSendError::PAYLOAD_TOO_LARGE;
    }
    if (error == PublisherLoanError::OUT_OF_CHUNKS) {
        return RpcSendError::OUT_OF_CHUNKS;
    }
    return RpcSendError::INTERNAL_ERROR;
}
} // namespace

RpcChunkSender::RpcChunkSender(MemoryManager& memory) noexcept : memory_(memory), waitsetNotifier_(memory) {}

namespace {
LoanContext MakeRpcLoanContext(const RpcSenderContext& sender) noexcept
{
    LoanContext context{};
    context.runtimeId = sender.runtimeId;
    context.ownerKind = sender.ownerKind;
    context.endpointId = sender.endpointId;
    context.endpointSlot = sender.endpointSlot;
    context.topicId = sender.serviceId;
    return context;
}
} // namespace

void RpcChunkSender::WriteRpcChunkPayload(ChunkHeader& chunk, uint8_t* rawPayload, uint32_t serviceId,
                                          const RpcHeader& rpcHeader, const void* payload, uint32_t payloadSize,
                                          uint32_t totalSize) noexcept
{
    std::memcpy(rawPayload, &rpcHeader, sizeof(rpcHeader));
    if (payloadSize != 0U) {
        std::memcpy(rawPayload + sizeof(RpcHeader), payload, payloadSize);
    }
    chunk.topicId = serviceId;
    chunk.payloadSize = totalSize;
    chunk.sequence = static_cast<uint64_t>(rpcHeader.sequenceId);
    chunk.timestampNs = MemoryManager::NowNs();
}

RpcSendError RpcChunkSender::Send(const RpcSenderContext& sender, const RpcReceiverTarget& target,
                                  const RpcHeader& rpcHeader, const void* payload, uint32_t payloadSize) noexcept
{
    if (!memory_.State() || sender.runtimeId == INVALID_RUNTIME_ID || sender.endpointId == UINT32_MAX ||
        sender.endpointSlot == UINT32_MAX || sender.serviceId == INVALID_SERVICE_ID ||
        sender.ownerKind == LoanOwnerKind::NONE || (payloadSize != 0U && !payload)) {
        return RpcSendError::NOT_REGISTERED;
    }

    TargetOperationGuard targetOperation{target};
    if (!targetOperation.Valid()) {
        return RpcSendError::STALE_TARGET;
    }
    if (!ReserveQueueSlot(*target.receiver)) {
        return RpcSendError::QUEUE_FULL;
    }

    if (payloadSize > std::numeric_limits<uint32_t>::max() - sizeof(RpcHeader)) {
        target.receiver->queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
        return RpcSendError::PAYLOAD_TOO_LARGE;
    }
    const uint32_t totalSize = static_cast<uint32_t>(sizeof(RpcHeader)) + payloadSize;
    const auto context = MakeRpcLoanContext(sender);
    auto loan = memory_.GetChunkForSender(ChunkSettings{totalSize, alignof(RpcHeader)}, PayloadPoolKind::GENERAL,
                                          INVALID_POOL_ID, context);
    if (loan.error != PublisherLoanError::OK || !loan.chunk) {
        target.receiver->queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
        return FromLoanError(loan.error);
    }

    auto& chunk = *loan.chunk;
    auto* management = memory_.ManagementFor(chunk);
    auto* rawPayload = static_cast<uint8_t*>(loan.payload.payloadAddress);
    if (!management || !loan.payload.CanCpuAccessDirectly() || !rawPayload || totalSize > chunk.payloadCapacity ||
        totalSize > loan.payload.capacityBytes) {
        memory_.FreeChunk(chunk);
        target.receiver->queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
        return RpcSendError::INTERNAL_ERROR;
    }

    WriteRpcChunkPayload(chunk, rawPayload, sender.serviceId, rpcHeader, payload, payloadSize, totalSize);

    uint32_t expectedState = static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT);
    if (!management->state.compare_exchange_strong(expectedState, static_cast<uint32_t>(ChunkState::PUBLISHING),
                                                   std::memory_order_acq_rel, std::memory_order_acquire)) {
        memory_.FreeChunk(chunk);
        target.receiver->queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
        return RpcSendError::INTERNAL_ERROR;
    }

    return EnqueueRpcChunk(target, *management, totalSize, static_cast<uint64_t>(rpcHeader.sequenceId));
}

RpcSendError RpcChunkSender::EnqueueRpcChunk(const RpcReceiverTarget& target, ChunkManagement& management,
                                             uint32_t totalSize, uint64_t sequence) noexcept
{
    management.refCount.store(1U, std::memory_order_release);
    management.publishHoldActive.store(1U, std::memory_order_release);
    management.state.store(static_cast<uint32_t>(ChunkState::QUEUED), std::memory_order_release);
    ChunkRef ref{management.managementId, management.poolId, management.chunkId, totalSize, sequence};
    ref.queuePushNs = MemoryManager::NowNs();
    const auto prepared = waitsetNotifier_.PrepareNotification(*target.receiver, target.waitsetKind, target.expectedId);
    ref.waitsetNotifyNs = prepared.timestampNs;

    const bool retained = memory_.RetainRefLocked(ref);
    SubscriberChunkQueue::PushTicket ticket{};
    const bool pushed = retained && target.receiver->chunkQueue.TryPush(ref, ticket);
    if (retained && !pushed) {
        memory_.ReleaseRef(ref);
    }
    if (pushed) {
        waitsetNotifier_.PostPrepared(*target.receiver, target.waitsetKind, target.expectedId, prepared);
    } else {
        target.receiver->queuedCount.fetch_sub(1U, std::memory_order_acq_rel);
    }

    bool wasFreed = false;
    const bool released = memory_.ReleasePublishHoldLocked(ref, false, wasFreed);
    return pushed && released ? RpcSendError::OK : RpcSendError::INTERNAL_ERROR;
}

namespace {
bool ReclaimRpcLoan(MemPool& pool, PayloadPoolState& meta, ChunkHeader& header, ChunkManagement& management,
                    uint32_t runtimeId) noexcept
{
    const uint32_t stateValue = management.state.load(std::memory_order_acquire);
    if ((stateValue == static_cast<uint32_t>(ChunkState::PUBLISHING) ||
         stateValue == static_cast<uint32_t>(ChunkState::QUEUED)) &&
        management.publishHoldActive.load(std::memory_order_acquire) == 1U) {
        bool wasFreed = false;
        return pool.ReleasePublishHold(management, true, wasFreed) && wasFreed;
    }
    if (stateValue != static_cast<uint32_t>(ChunkState::DMA_IN_FLIGHT) &&
        stateValue != static_cast<uint32_t>(ChunkState::LOAN_RESERVED) &&
        stateValue != static_cast<uint32_t>(ChunkState::PUBLISHING)) {
        return false;
    }
    if (!pool.ReclaimLoanedChunk(header, management, runtimeId)) {
        return false;
    }
    meta.chunksReclaimed.fetch_add(1U, std::memory_order_relaxed);
    return true;
}
} // namespace

uint32_t RpcChunkSender::ReclaimOrphanLoans(uint32_t runtimeId, LoanOwnerKind ownerKind) noexcept
{
    auto* state = memory_.State();
    if (!state || runtimeId == INVALID_RUNTIME_ID || ownerKind == LoanOwnerKind::NONE) {
        return 0U;
    }

    uint32_t freedChunks = 0U;
    for (uint32_t poolId = 0U; poolId < state->mepoo.nPools; ++poolId) {
        auto* pool = memory_.GetMemPool(poolId);
        auto* meta = pool ? pool->State() : nullptr;
        if (!pool || !meta) {
            continue;
        }
        for (uint32_t chunkId = 0U; chunkId < meta->chunkCount; ++chunkId) {
            auto* management = pool->ManagementAt(chunkId);
            auto* header = pool->HeaderAt(chunkId);
            if (!management || !header || management->loanOwnerRuntimeId.load(std::memory_order_acquire) != runtimeId ||
                management->loanOwnerKind.load(std::memory_order_acquire) != static_cast<uint32_t>(ownerKind)) {
                continue;
            }
            if (ReclaimRpcLoan(*pool, *meta, *header, *management, runtimeId)) {
                ++freedChunks;
            }
        }
    }
    return freedChunks;
}

} // namespace dma_broker
