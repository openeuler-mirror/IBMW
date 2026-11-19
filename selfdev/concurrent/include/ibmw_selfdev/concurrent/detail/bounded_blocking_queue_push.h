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

#pragma once

// BoundedBlockingQueue: the producer side.
// Included at the end of ibmw_selfdev/concurrent/bounded_blocking_queue.h.
#include "ibmw_selfdev/concurrent/bounded_blocking_queue.h"

namespace ibmw::selfdev::concurrent {
inline namespace IBMW_SELFDEV_BARRIER_NS {

// Takes the next ticket unless the queue is full. seq_cst: see Wake().
template <class T>
inline bool BoundedBlockingQueue<T>::Claim(uint64_t& ticket)
{
    const size_t capacity = capacity_.load(std::memory_order_relaxed);
    if (capacity == kUnbounded) {
        ticket = tail_.fetch_add(1, std::memory_order_seq_cst);
        return true;
    }
    uint64_t t = tail_.load(std::memory_order_relaxed);
    while (true) {
        // A cached popped newer than t only means t is stale; the CAS fails then.
        uint64_t popped = popped_cache_.load(std::memory_order_relaxed);
        if (t >= popped && t - popped >= capacity) {
            popped = head_.popped.load(std::memory_order_acquire);
            popped_cache_.store(popped, std::memory_order_relaxed);
            if (t >= popped && t - popped >= capacity) {
                return false;
            }
        }
        if (tail_.compare_exchange_weak(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed)) {
            ticket = t;
            return true;
        }
    }
}

// Writes the item for `ticket`. If that throws, the ticket becomes a
// skipped slot: consumers step over it, and Size() does not count it.
template <class T>
template <class... Args>
inline void BoundedBlockingQueue<T>::Publish(uint64_t ticket, Args&&... args)
{
    Lane& ln = lanes_[ticket % kLanes];
    const uint64_t li = ticket / kLanes;
    if (ln.turn.load(std::memory_order_acquire) != li) {
        // The lane's previous producer is still writing: more than kLanes
        // pushes in flight, or it was preempted. The ticket is ours, so wait
        // even if aborted.
        Wait(
            kFrontSleeper, [&ln, li] { return ln.turn.load(std::memory_order_acquire) != li; }, kIgnoreAbort,
            kNoDeadline);
    }
    // However this ends, the lane passes to its next producer and consumers
    // are woken: they wait for a skipped ticket too, which holds a capacity
    // slot until one of them steps over it.
    struct PassTurn {
        BoundedBlockingQueue& q;
        Lane& ln;
        uint64_t next;
        ~PassTurn()
        {
            ln.turn.store(next, std::memory_order_release);
            detail::LightBarrier();
            q.Wake(kPopSleeper, 1);
        }
    } pass{*this, ln, li + 1};
    Cell* cell;
    try {
        cell = &ProducerCell(ln, li);
    } catch (...) {
        // No block for this ticket: consumers find the block missing after
        // the turn has passed it (see Probe()).
        skipped_.fetch_add(1, std::memory_order_relaxed);
        throw;
    }
    try {
        ::new (static_cast<void*>(cell->storage)) T(std::forward<Args>(args)...);
    } catch (...) {
        skipped_.fetch_add(1, std::memory_order_relaxed);
        cell->state.store(kSkipped, std::memory_order_release);
        throw;
    }
    cell->state.store(kFull, std::memory_order_release);
}

// Under the lane turn. Links blocks up to the one holding lane index li;
// may throw (allocation) with the chain still consistent.
template <class T>
inline auto BoundedBlockingQueue<T>::ProducerCell(Lane& ln, uint64_t li) -> Cell&
{
    const uint64_t seq = li / kBlockSlots;
    while (ln.tail_seq < seq) {
        Block* b = TakeSpare(ln);
        // Normally li is the first index of the new block. Earlier indexes in
        // it belong to pushes whose block allocation failed.
        const size_t lost = ln.tail_seq + 1 < seq ? kBlockSlots : Index(li);
        for (size_t k = 0; k < lost; ++k) {
            b->cells[k].state.store(kSkipped, std::memory_order_relaxed);
        }
        ln.tail_block->next.store(b, std::memory_order_release);
        ln.tail_block = b;
        ++ln.tail_seq;
    }
    return ln.tail_block->cells[Index(li)];
}

} // namespace IBMW_SELFDEV_BARRIER_NS
} // namespace ibmw::selfdev::concurrent
