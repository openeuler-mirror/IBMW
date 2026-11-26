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

// BoundedBlockingQueue: the consumer side.
// Included at the end of ibmw_selfdev/concurrent/bounded_blocking_queue.h.
#include "ibmw_selfdev/concurrent/bounded_blocking_queue.h"

namespace ibmw::selfdev::concurrent {
inline namespace IBMW_SELFDEV_BARRIER_NS {

// Front::kItem when an item was taken, else why not. With `hold` (Pop,
// PopFor) a consumer waits at the front only until the hold's deadline or
// an Abort(); without (TryPop, Clear) it takes the front ticket first and
// then waits for it as long as needed.
template <class T>
inline auto BoundedBlockingQueue<T>::TryPopImpl(T& out, Hold* hold) -> Front
{
    size_t passed = 0;
    if constexpr (kTicketedPop) {
        // Move the item out first and assign it afterwards, so whatever `out`
        // held (e.g. a callable's heap state) is destroyed after the lane is
        // handed to the next consumer and waiters are woken.
        alignas(T) unsigned char buf[sizeof(T)];
        T* tmp = nullptr;
        const Front front = TakeFront(
            [&tmp, &buf](T& item) noexcept { tmp = ::new (static_cast<void*>(buf)) T(std::move(item)); }, passed, hold);
        if (passed != 0) {
            OnPopped(passed);
        }
        if (front == Front::kItem) {
            out = std::move(*tmp);
            tmp->~T();
        }
        return front;
    } else {
        // A throwing move leaves the item queued, but skipped tickets passed
        // before it are gone and their slots free.
        struct Notify {
            BoundedBlockingQueue& q;
            size_t& passed;
            ~Notify()
            {
                if (passed != 0) {
                    q.OnPopped(passed);
                }
            }
        } notify{*this, passed};
        return TakeFront([&out](T& item) { out = std::move(item); }, passed, hold);
    }
}

template <class T>
inline bool BoundedBlockingQueue<T>::PopUntil(T& out, Clock::time_point deadline)
{
    const uint64_t epoch = abort_.load(std::memory_order_seq_cst);
    if ((epoch & 1) != 0) {
        return false;
    }
    Hold hold{epoch, deadline};
    bool waited = false;
    bool signalled = false; // see Wait()
    while (true) {
        Woken woken = Woken::kRetry;
        bool taken = false;
        // At most the ticket this call takes (head_.popped only grows); read
        // only once a sleep of this call may have been signalled.
        const uint64_t from = signalled ? head_.popped.load(std::memory_order_relaxed) : 0;
        try {
            switch (TryPopImpl(out, &hold)) {
                case Front::kItem:
                    taken = true;
                    break;
                case Front::kEmpty:
                    woken = Wait(kPopSleeper, [this] { return EmptyNow(); }, epoch, deadline, &signalled);
                    waited = true;
                    break;
                case Front::kNotReady:
                    // A hold that ended gives up below, as a wait that did.
                    woken = hold.woken != Woken::kRetry
                                ? hold.woken
                                : WaitFront(head_.popped.load(std::memory_order_seq_cst), epoch, deadline);
                    break;
            }
        } catch (...) {
            GiveUp(); // a throwing move left the item queued, or a wait failed
            throw;
        }
        if (taken) {
            IBMW_SELFDEV_BBQ_RACE_POINT(kTaken);
            // A push may not wake a sleeper while a consumer spins (see
            // Wake()), so after a wait pass the signal on for the items left if
            // the wake of any of them may have been skipped. If this call was
            // signalled, also if the item it took may be one whose wake was
            // skipped (one taken from `from` on): the signal was then for
            // another item. Not for every signalled call: that cost about 10%
            // CPU in the sparse cases of the queue benchmark on the board.
            if (waited && skip_gate_.Outstanding(signalled ? from : head_.popped.load(std::memory_order_relaxed)) &&
                !EmptyNow()) {
                Wake(kPopSleeper, 1);
            }
            return true;
        }
        if (woken != Woken::kRetry) {
            return GiveUp();
        }
        if (abort_.load(std::memory_order_seq_cst) != epoch) {
            return GiveUp();
        }
    }
}

// Hands the oldest item to take(item) and removes it, stepping over
// skipped tickets; `passed` counts the tickets removed and not yet
// reported to OnPopped(). Without kTicketedPop it never waits, and a
// throwing take leaves the item queued.
template <class T>
template <class Take>
inline auto BoundedBlockingQueue<T>::TakeFront(Take&& take, size_t& passed, Hold* hold) -> Front
{
    if constexpr (kTicketedPop) {
        return hold == nullptr ? TakeClaimed(take, passed) : TakeHeld(take, passed, *hold);
    } else {
        std::lock_guard<detail::AdaptiveMutex> lock(head_.mu);
        return PopFrontLocked(take, passed);
    }
}

// Lock-free consumers own the consumer side of lane ln for lane index li
// (Probe() and the cell's item) in one of two ways:
//  - TakeClaimed() first removes the ticket (head_.popped: t -> t + 1),
//    then waits until head_turn == li;
//  - TakeHeld() first takes the lane (head_turn: li -> li | kBusy), then
//    re-reads head_.popped and keeps the lane only if it is still t; it
//    removes the ticket only once the item is there, so it can let go of
//    the lane after a deadline without having taken anything.
// All four steps are seq_cst. If TakeHeld() re-reads t, TakeClaimed()'s
// removal comes later, so TakeClaimed() then reads li | kBusy and waits,
// and TakeHeld()'s own removal fails. If TakeClaimed() read li first,
// TakeHeld() re-reads t + 1 and lets go without touching the lane. Letting
// go is a CAS li | kBusy -> li, so it never undoes TakeClaimed()'s li + 1.
// The owner hands the lane on with head_turn = li + 1.

// Pop / PopFor.
template <class T>
template <class Take>
inline auto BoundedBlockingQueue<T>::TakeHeld(Take& take, size_t& passed, Hold& hold) -> Front
{
    uint64_t ticket = head_.popped.load(std::memory_order_seq_cst);
    while (true) {
        if (!Pending(ticket)) {
            return Front::kEmpty;
        }
        Lane& ln = lanes_[ticket % kLanes];
        const uint64_t li = ticket / kLanes;
        uint64_t free = li;
        if (!ln.head_turn.compare_exchange_strong(free, li | kBusy, std::memory_order_seq_cst,
                                                  std::memory_order_relaxed)) {
            if (!AwaitLaneOwner(ln, li, ticket)) {
                return Front::kNotReady;
            }
            continue;
        }
        if (const uint64_t now = head_.popped.load(std::memory_order_seq_cst); now != ticket) {
            LetGo(ln, li);
            ticket = now;
            continue;
        }
        Cell* cell = nullptr;
        Slot slot;
        if (!AwaitSlot(ln, li, cell, slot, passed, hold)) {
            return Front::kNotReady;
        }
        if (!head_.popped.compare_exchange_strong(ticket, ticket + 1, std::memory_order_seq_cst,
                                                  std::memory_order_seq_cst)) {
            // TakeClaimed() removed it meanwhile and waits for the lane.
            LetGo(ln, li);
            continue;
        }
        ++passed;
        TakeSlot(take, ln, li, slot, cell);
        if (slot == Slot::kItem) {
            return Front::kItem;
        }
        ++ticket;
    }
}

// TakeHeld() could not take lane ln for li: another consumer owns the lane,
// the lane's previous consumer is not done, or `ticket` is gone. An owner is
// usually about to move on: give it a moment, then let PopUntil() sleep in
// WaitFront() (false). True with `ticket` the front to try next.
template <class T>
[[gnu::always_inline]] inline bool BoundedBlockingQueue<T>::AwaitLaneOwner(Lane& ln, uint64_t li, uint64_t& ticket)
{
    uint64_t now = head_.popped.load(std::memory_order_seq_cst);
    for (int n = 0; now == ticket && ln.head_turn.load(std::memory_order_relaxed) != li; ++n) {
        if (n == kWaitSpins) {
            return false;
        }
        detail::CpuRelax();
        now = head_.popped.load(std::memory_order_seq_cst);
    }
    ticket = now;
    return true;
}

// TakeHeld(), holding lane ln for li: waits until the cell is no longer being
// written. False, with the lane let go, if the hold ended first.
template <class T>
[[gnu::always_inline]] inline bool BoundedBlockingQueue<T>::AwaitSlot(Lane& ln, uint64_t li, Cell*& cell, Slot& slot,
                                                                      size_t& passed, Hold& hold)
{
    while ((slot = Probe(ln, li, cell)) == Slot::kNotReady) {
        if (passed != 0) {
            OnPopped(passed);
            passed = 0;
        }
        // Its producer is writing the item; a sleeper is woken when that
        // producer passes the lane turn.
        hold.woken = Wait(
            kFrontSleeper, [this, &ln, &li, &cell] { return Probe(ln, li, cell) == Slot::kNotReady; }, hold.epoch,
            hold.deadline);
        if (hold.woken != Woken::kRetry) {
            LetGo(ln, li);
            return false;
        }
    }
    return true;
}

// TryPop / Clear / the destructor.
template <class T>
template <class Take>
inline auto BoundedBlockingQueue<T>::TakeClaimed(Take& take, size_t& passed) -> Front
{
    uint64_t ticket = head_.popped.load(std::memory_order_relaxed);
    while (true) {
        do {
            if (!Pending(ticket)) {
                return Front::kEmpty;
            }
        } while (!head_.popped.compare_exchange_weak(ticket, ticket + 1, std::memory_order_seq_cst,
                                                     std::memory_order_relaxed));
        ++passed;
        Lane& ln = lanes_[ticket % kLanes];
        const uint64_t li = ticket / kLanes;
        // Before sleeping, report what was removed: a Pop() waiting for the
        // front, or a Push() waiting for a slot, can go on meanwhile.
        const auto flush = [this, &passed] {
            OnPopped(passed);
            passed = 0;
        };
        if (ln.head_turn.load(std::memory_order_seq_cst) != li) {
            flush();
            Wait(
                kFrontSleeper, [&ln, &li] { return ln.head_turn.load(std::memory_order_seq_cst) != li; }, kIgnoreAbort,
                kNoDeadline);
        }
        Cell* cell = nullptr;
        Slot slot;
        while ((slot = Probe(ln, li, cell)) == Slot::kNotReady) {
            if (passed != 0) {
                flush();
            }
            Wait(
                kFrontSleeper, [this, &ln, &li, &cell] { return Probe(ln, li, cell) == Slot::kNotReady; }, kIgnoreAbort,
                kNoDeadline);
        }
        TakeSlot(take, ln, li, slot, cell);
        // The caller reports `passed`; with nothing left to report, the lane's
        // next consumer still has to hear about head_turn.
        if (passed == 0) {
            OnPopped(0);
        }
        if (slot == Slot::kItem) {
            return Front::kItem;
        }
        ticket = head_.popped.load(std::memory_order_relaxed);
    }
}

// Under head_.mu (without kTicketedPop).
template <class T>
template <class Take>
inline auto BoundedBlockingQueue<T>::PopFrontLocked(Take& take, size_t& passed) -> Front
{
    while (true) {
        const uint64_t popped = head_.popped.load(std::memory_order_relaxed);
        if (!Pending(popped)) {
            return Front::kEmpty;
        }
        Cell* cell = nullptr;
        const Slot slot = Probe(lanes_[popped % kLanes], popped / kLanes, cell);
        if (slot == Slot::kNotReady) {
            return Front::kNotReady;
        }
        if (slot == Slot::kItem) {
            T* item = cell->Item();
            take(*item);
            item->~T();
            head_.popped.store(popped + 1, std::memory_order_seq_cst); // see Wake()
            ++passed;
            return Front::kItem;
        }
        // Uncount before advancing, so Size() never subtracts it twice.
        skipped_.fetch_sub(1, std::memory_order_relaxed);
        head_.popped.store(popped + 1, std::memory_order_seq_cst);
        ++passed;
    }
}

// Called by the owner of the consumer side of lane ln (lane held, or
// head_.mu). Moves head_block forward to the block holding li and reports
// the cell; Slot::kSkipped with no cell when that push got no block.
template <class T>
inline auto BoundedBlockingQueue<T>::Probe(Lane& ln, uint64_t li, Cell*& cell) -> Slot
{
    while (ln.head_seq != li / kBlockSlots) {
        Block* next = ln.head_block->next.load(std::memory_order_acquire);
        if (next == nullptr) {
            // Its producer links the block before passing the turn; a later
            // producer links it with li's cell marked skipped.
            if (ln.turn.load(std::memory_order_acquire) <= li) {
                return Slot::kNotReady;
            }
            next = ln.head_block->next.load(std::memory_order_acquire);
            if (next == nullptr) {
                cell = nullptr;
                return Slot::kSkipped;
            }
        }
        Recycle(ln, std::exchange(ln.head_block, next));
        ++ln.head_seq;
    }
    cell = &ln.head_block->cells[Index(li)];
    switch (cell->state.load(std::memory_order_acquire)) {
        case kFull:
            return Slot::kItem;
        case kSkipped:
            return Slot::kSkipped;
        default:
            return Slot::kNotReady;
    }
}

// After TakeFront found ticket t at the front but could not take it:
// waits until the lane's consumer side is free (another consumer holds
// it, or the lane's previous consumer is not done) or, without
// kTicketedPop, until its push is finished; or until t is no longer the
// front.
template <class T>
inline auto BoundedBlockingQueue<T>::WaitFront(uint64_t t, uint64_t epoch, Clock::time_point deadline) -> Woken
{
    Lane& ln = lanes_[t % kLanes];
    const uint64_t li = t / kLanes;
    const auto front = [this, t] {
        return head_.popped.load(std::memory_order_acquire) == t && t < tail_.load(std::memory_order_acquire);
    };
    if constexpr (kTicketedPop) {
        return Wait(
            kFrontSleeper, [&ln, &li, &front] { return ln.head_turn.load(std::memory_order_acquire) != li && front(); },
            epoch, deadline);
    } else {
        return Wait(
            kFrontSleeper, [&ln, &li, &front] { return ln.turn.load(std::memory_order_acquire) <= li && front(); },
            epoch, deadline);
    }
}

} // namespace IBMW_SELFDEV_BARRIER_NS
} // namespace ibmw::selfdev::concurrent
