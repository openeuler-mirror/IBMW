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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_CHUNK_QUEUE_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_CHUNK_QUEUE_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/chunk_ref.h"

#include <atomic>
#include <cstdint>
#include <utility>

namespace dma_broker {

// Fixed-capacity sequence queue. Normal operation is MPSC; queue-full
// handling may also dequeue from a producer so the oldest sample can be
// discarded without a subscriber-side mutex.
class SubscriberChunkQueue {
    static_assert(SUBSCRIBER_QUEUE_CAPACITY > 1U, "subscriber queue capacity must be larger than one");
    static_assert((SUBSCRIBER_QUEUE_CAPACITY & (SUBSCRIBER_QUEUE_CAPACITY - 1U)) == 0U,
                  "subscriber queue capacity must be a power of two");

public:
    struct PushTicket {
        uint32_t entryIndex{0U};
        uint64_t position{0U};
    };

    SubscriberChunkQueue() noexcept { Reset(); }

    SubscriberChunkQueue(const SubscriberChunkQueue&) = delete;
    SubscriberChunkQueue& operator=(const SubscriberChunkQueue&) = delete;

    void Reset() noexcept
    {
        enqueuePosition_.store(0U, std::memory_order_relaxed);
        dequeuePosition_.store(0U, std::memory_order_relaxed);
        hasLostChunks_.store(false, std::memory_order_relaxed);
        for (uint64_t i = 0U; i < SUBSCRIBER_QUEUE_CAPACITY; ++i) {
            slots_[i].ref = ChunkRef{};
            slots_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    template <typename DropHandler>
    bool Push(const ChunkRef& ref, DropHandler&& dropHandler, PushTicket& ticket) noexcept
    {
        while (!TryPush(ref, ticket)) {
            ChunkRef dropped{};
            if (TryPop(dropped)) {
                hasLostChunks_.store(true, std::memory_order_relaxed);
                dropHandler(dropped);
            }
        }
        return true;
    }

    bool TryPush(const ChunkRef& ref, PushTicket& ticket) noexcept
    {
        uint64_t position = enqueuePosition_.load(std::memory_order_relaxed);
        Slot* slot = nullptr;
        while (true) {
            slot = &slots_[position & INDEX_MASK];
            const uint64_t sequence = slot->sequence.load(std::memory_order_acquire);
            if (sequence == position) {
                if (enqueuePosition_.compare_exchange_weak(position, position + 1U, std::memory_order_relaxed,
                                                           std::memory_order_relaxed)) {
                    break;
                }
            } else if (SequencePrecedes(sequence, position)) {
                return false;
            } else {
                position = enqueuePosition_.load(std::memory_order_relaxed);
            }
        }

        slot->ref = ref;
        slot->sequence.store(position + 1U, std::memory_order_release);
        ticket.entryIndex = static_cast<uint32_t>(position & INDEX_MASK);
        ticket.position = position;
        return true;
    }

    bool TryPop(ChunkRef& ref) noexcept
    {
        uint64_t position = dequeuePosition_.load(std::memory_order_relaxed);
        Slot* slot = nullptr;
        while (true) {
            slot = &slots_[position & INDEX_MASK];
            const uint64_t sequence = slot->sequence.load(std::memory_order_acquire);
            const uint64_t expectedSequence = position + 1U;
            if (sequence == expectedSequence) {
                if (dequeuePosition_.compare_exchange_weak(position, position + 1U, std::memory_order_relaxed,
                                                           std::memory_order_relaxed)) {
                    break;
                }
            } else if (SequencePrecedes(sequence, expectedSequence)) {
                return false;
            } else {
                position = dequeuePosition_.load(std::memory_order_relaxed);
            }
        }

        ref = slot->ref;
        slot->ref = ChunkRef{};
        slot->sequence.store(position + SUBSCRIBER_QUEUE_CAPACITY, std::memory_order_release);
        return true;
    }

    bool Empty() const noexcept
    {
        uint64_t position = dequeuePosition_.load(std::memory_order_relaxed);
        while (true) {
            const auto& slot = slots_[position & INDEX_MASK];
            const uint64_t sequence = slot.sequence.load(std::memory_order_acquire);
            const uint64_t expectedSequence = position + 1U;
            if (sequence == expectedSequence) {
                return false;
            }
            if (SequencePrecedes(sequence, expectedSequence)) {
                return true;
            }
            position = dequeuePosition_.load(std::memory_order_relaxed);
        }
    }

    uint32_t Size() const noexcept
    {
        const uint64_t enqueue = enqueuePosition_.load(std::memory_order_acquire);
        const uint64_t dequeue = dequeuePosition_.load(std::memory_order_acquire);
        const uint64_t difference = enqueue - dequeue;
        return static_cast<uint32_t>(difference > SUBSCRIBER_QUEUE_CAPACITY ? SUBSCRIBER_QUEUE_CAPACITY : difference);
    }

    bool HasLostChunks() const noexcept { return hasLostChunks_.load(std::memory_order_relaxed); }

    ChunkRef EntrySnapshot(uint32_t index) const noexcept
    {
        return index < SUBSCRIBER_QUEUE_CAPACITY ? slots_[index].ref : ChunkRef{};
    }

private:
    static constexpr uint64_t INDEX_MASK = SUBSCRIBER_QUEUE_CAPACITY - 1U;
    static constexpr uint64_t SERIAL_HALF_RANGE = uint64_t{1U} << 63U;

    // Serial-number comparison keeps the queue valid when the monotonic
    // positions eventually wrap. Queue states never span half the u64 range.
    static bool SequencePrecedes(uint64_t sequence, uint64_t expected) noexcept
    {
        return sequence != expected && (expected - sequence) < SERIAL_HALF_RANGE;
    }

    struct Slot {
        Slot() noexcept {}

        std::atomic<uint64_t> sequence;
        ChunkRef ref;
    };

    alignas(64) Slot slots_[SUBSCRIBER_QUEUE_CAPACITY];
    alignas(64) std::atomic<uint64_t> enqueuePosition_;
    alignas(64) std::atomic<uint64_t> dequeuePosition_;
    std::atomic<bool> hasLostChunks_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_SUBSCRIBER_CHUNK_QUEUE_HPP
