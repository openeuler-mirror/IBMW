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

#include "dma_broker/internal/popo/building_blocks/chunk_receiver.h"

#include "dma_broker/internal/popo/ports/subscriber_port_data.h"

#include <atomic>

namespace dma_broker {
namespace {
class ReceiverOperationGuard {
public:
    ReceiverOperationGuard(SubscriberPortData& port, uint32_t subscriberId) noexcept
        : port_(&port), subscriberId_(subscriberId)
    {
        if (subscriberId == 0U || !IsSubscriberPortActive(port.lifecycle) ||
            port.subscriberId.load(std::memory_order_acquire) != subscriberId) {
            return;
        }

        port.receiverOperations.fetch_add(1U, std::memory_order_acq_rel);
        if (!IsSubscriberPortActive(port.lifecycle) ||
            port.subscriberId.load(std::memory_order_acquire) != subscriberId) {
            port.receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
            return;
        }
        generation_ = port.generation.load(std::memory_order_acquire);
        valid_ = generation_ != 0U;
        if (!valid_) {
            port.receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    ~ReceiverOperationGuard() noexcept
    {
        if (valid_) {
            port_->receiverOperations.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    ReceiverOperationGuard(const ReceiverOperationGuard&) = delete;
    ReceiverOperationGuard& operator=(const ReceiverOperationGuard&) = delete;

    bool Valid() const noexcept { return valid_; }

    uint32_t Generation() const noexcept { return generation_; }

private:
    SubscriberPortData* port_{nullptr};
    uint32_t subscriberId_{0U};
    uint32_t generation_{0U};
    bool valid_{false};
};
} // namespace

ChunkReceiver::ChunkReceiver(MemoryManager& memory) noexcept : memory_(memory), waitsetNotifier_(memory) {}

SubscriberTakeResult ChunkReceiver::TryGet(SubscriberPortData& port, uint32_t subscriberId) noexcept
{
    if (!memory_.State()) {
        return SubscriberTakeResult{SubscriberTakeError::NOT_REGISTERED, {}};
    }

    ReceiverOperationGuard operation{port, subscriberId};
    if (!operation.Valid()) {
        return SubscriberTakeResult{SubscriberTakeError::NOT_REGISTERED, {}};
    }

    if (port.usedChunks.Full()) {
        port.overlimitTakeDrops.fetch_add(1U, std::memory_order_relaxed);
        return SubscriberTakeResult{SubscriberTakeError::TOO_MANY_CHUNKS_HELD, {}};
    }

    ChunkRef ref{};
    if (!port.chunkQueue.TryPop(ref)) {
        return SubscriberTakeResult{SubscriberTakeError::TIMEOUT, {}};
    }

    waitsetNotifier_.ResetIfQueueDrained(port);

    if (port.usedChunks.Insert(ref, operation.Generation())) {
        port.userHeld.store(port.usedChunks.Size(), std::memory_order_release);
        return SubscriberTakeResult{SubscriberTakeError::OK, ref};
    }

    memory_.ReleaseRef(ref);
    return SubscriberTakeResult{SubscriberTakeError::TOO_MANY_CHUNKS_HELD, {}};
}

bool ChunkReceiver::Release(SubscriberPortData& port, uint32_t subscriberId, const ChunkRef& ref) noexcept
{
    ReceiverOperationGuard operation{port, subscriberId};
    if (!operation.Valid()) {
        return false;
    }

    const bool removed = port.usedChunks.Remove(ref, operation.Generation());
    if (!removed) {
        return false;
    }

    port.userHeld.store(port.usedChunks.Size(), std::memory_order_release);
    return memory_.ReleaseRef(ref);
}

bool ChunkReceiver::Release(SubscriberPortData& port, uint32_t subscriberId, const void* payload) noexcept
{
    ChunkRef ref{};
    return memory_.ResolveChunkRef(payload, ref) &&
           memory_.GetPayloadMemoryDomain(ref) == PayloadMemoryDomain::CPU_SHM && Release(port, subscriberId, ref);
}

uint32_t ChunkReceiver::ReclaimSubscriberChunks(SubscriberPortData& port) noexcept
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
    while (port.chunkQueue.TryPop(ref)) {
        releaseOne(ref);
    }

    port.usedChunks.ReclaimAll([&releaseOne](uint32_t managementId) {
        ChunkRef heldRef{};
        heldRef.managementId = managementId;
        releaseOne(heldRef);
    });

    port.chunkQueue.Reset();
    port.usedChunks.Reset(1U);
    port.userHeld.store(0U, std::memory_order_relaxed);
    port.receiverOperations.store(0U, std::memory_order_relaxed);
    port.maxHeld = 1U;
    port.overlimitTakeDrops.store(0U, std::memory_order_relaxed);
    return freedChunks;
}

bool ChunkReceiver::HasData(SubscriberPortData& port, uint32_t subscriberId) noexcept
{
    return subscriberId != 0U && IsSubscriberPortActive(port.lifecycle) &&
           port.subscriberId.load(std::memory_order_acquire) == subscriberId && !port.chunkQueue.Empty();
}

} // namespace dma_broker
