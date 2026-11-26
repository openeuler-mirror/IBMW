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

// BoundedBlockingQueue: waiting and waking.
// Included at the end of ibmw_selfdev/concurrent/bounded_blocking_queue.h.
#include "ibmw_selfdev/concurrent/bounded_blocking_queue.h"

namespace ibmw::selfdev::concurrent {
inline namespace IBMW_SELFDEV_BARRIER_NS {

// now + timeout, or kNoDeadline if that is past the clock's range. For
// integer ticks the range check only divides, so it cannot overflow.
template <class T>
template <class Rep, class Period>
inline auto BoundedBlockingQueue<T>::DeadlineAfter(std::chrono::duration<Rep, Period> timeout) -> Clock::time_point
{
    using std::chrono::duration;
    using ToClock = std::ratio_divide<Period, Clock::period>;
    const Clock::time_point now = Clock::now();
    if (!(timeout > timeout.zero())) {
        return now; // also NaN
    }
    const Clock::duration left = kNoDeadline - now;
    if constexpr (!std::chrono::treat_as_floating_point_v<Rep> && ToClock::den == 1) {
        // Whole multiples of a clock tick (seconds, ms, ...): compare in them.
        using Wide = duration<std::common_type_t<Rep, Clock::rep>, Period>;
        const Wide wide(timeout);
        if (wide > std::chrono::floor<Wide>(left)) {
            return kNoDeadline;
        }
        return now + std::chrono::duration_cast<Clock::duration>(wide);
    } else if constexpr (!std::chrono::treat_as_floating_point_v<Rep> && ToClock::num == 1) {
        // Fractions of a tick (ps, ...): in ticks the timeout only gets smaller.
        const Clock::duration ticks = std::chrono::ceil<Clock::duration>(timeout);
        return ticks >= left ? kNoDeadline : now + ticks;
    } else {
        // Floating ticks or odd ratios; long double keeps ns exact to ~2^64.
        using Ld = duration<long double, Clock::period>;
        if (Ld(timeout) >= Ld(left)) {
            return kNoDeadline;
        }
        return now + std::chrono::ceil<Clock::duration>(Ld(timeout));
    }
}

// Waits while blocked(): spins, then counts itself in sleepers_ under
// `kind` and sleeps on that kind's condition variable. kRetry once
// blocked() is false, else why it stopped. A pop waiter sets
// *signalled if it may have been signalled while asleep (see SleepPop()).
template <class T>
template <class Blocked>
inline auto BoundedBlockingQueue<T>::Wait(uint64_t kind, Blocked blocked, uint64_t epoch, Clock::time_point deadline,
                                          bool* signalled) -> Woken
{
    std::condition_variable& cv = kind == kPopSleeper ? not_empty_ : kind == kPushSleeper ? not_full_ : progress_;
    const auto aborted = [this, &epoch] {
        return epoch != kIgnoreAbort && abort_.load(std::memory_order_seq_cst) != epoch;
    };
    if (deadline != kNoDeadline && Clock::now() >= deadline) {
        // Nothing left to wait for (PopFor(0), or a retry after the deadline).
        if (!blocked()) {
            return Woken::kRetry;
        }
        return aborted() ? Woken::kAborted : Woken::kTimeout;
    }
    // Looked up after the spins, by a pop waiter only.
    detail::SlowFlag<kSlowFlagBits> slow;
    // A pop waiter is counted in pop_spinners_ until it is counted in
    // sleepers_ or stops waiting (see Wake()).
    struct Spinning {
        explicit Spinning(std::atomic<uint64_t>* s) : spinners(s)
        {
            if (spinners != nullptr) {
                spinners->fetch_add(1, std::memory_order_seq_cst);
            }
        }
        ~Spinning() { Stop(); }
        void Stop()
        {
            if (spinners != nullptr) {
                spinners->fetch_sub(1, std::memory_order_seq_cst);
            }
            spinners = nullptr;
        }
        std::atomic<uint64_t>* spinners;
    } spinning{kind == kPopSleeper ? &pop_spinners_ : nullptr};
    if (kind == kPopSleeper) {
        IBMW_SELFDEV_BBQ_RACE_POINT(kCounted); // counted in pop_spinners_, before any spin
    }
    Woken spun = Woken::kRetry;
    if (SpinWait(kind, blocked, aborted, deadline, slow, spun)) {
        return spun;
    }
    IBMW_SELFDEV_BBQ_RACE_POINT(kSpun); // still counted in pop_spinners_
    // Counted, and for a front sleeper the HeavyBarrier() (an IPI to every
    // running thread, microseconds) done, before taking wait_mu_, so other
    // sleepers and wakers do not wait for it; see Wake() for why blocked()
    // need only be re-checked under the lock.
    sleepers_.fetch_add(kind, std::memory_order_seq_cst);
    spinning.Stop();
    struct Uncount { // also if taking the lock throws
        std::atomic<uint64_t>& sleepers;
        uint64_t kind;
        ~Uncount() { sleepers.fetch_sub(kind, std::memory_order_relaxed); }
    } uncount{sleepers_, kind};
    return SleepWait(kind, cv, blocked, aborted, deadline, slow, signalled);
}

// The spins and yields of Wait(). Short waits (an item about to be written,
// a slot about to be freed) end here, without a futex sleep on this side or
// a wake on the other: true, with `woken` saying how. False to sleep.
template <class T>
template <class Blocked, class IsAborted>
[[gnu::always_inline]] inline bool BoundedBlockingQueue<T>::SpinWait(uint64_t kind, Blocked& blocked,
                                                                     IsAborted& aborted, Clock::time_point deadline,
                                                                     detail::SlowFlag<kSlowFlagBits>& slow,
                                                                     Woken& woken)
{
    YieldBudget* budget = kind == kPopSleeper ? &pop_yields_ : kind == kPushSleeper ? &push_yields_ : nullptr;
    // Yields from the budget, and in all; set after the spins.
    int budgeted = 0;
    int yields = 0;
    for (int n = 0; n < kWaitSpins + yields; ++n) {
        if (n < kWaitSpins) {
            detail::CpuRelax();
        } else {
            const Clock::time_point before = Clock::now();
            std::this_thread::yield();
            slow.Set(Clock::now() - before > kYieldStall);
        }
        if (!blocked()) {
            if (budget != nullptr && n < kWaitSpins + budgeted) {
                budget->Hit();
            }
            woken = Woken::kRetry;
            return true;
        }
        if (aborted()) {
            woken = Woken::kAborted;
            return true;
        }
        if (n == kWaitSpins - 1) {
            yields = YieldsAfterSpins(kind, slow, budget, budgeted);
        }
        // A yield can take a whole time slice.
        if (n >= kWaitSpins && deadline != kNoDeadline && Clock::now() >= deadline) {
            woken = Woken::kTimeout;
            return true;
        }
    }
    if (budget != nullptr) {
        budget->Miss();
    }
    return false;
}

// After the spins of SpinWait(): binds a pop waiter's `slow` flag, drops
// the budget while skips are off and sets `budgeted`; returns the yields to
// make in all.
template <class T>
[[gnu::always_inline]] inline int BoundedBlockingQueue<T>::YieldsAfterSpins(uint64_t kind,
                                                                            detail::SlowFlag<kSlowFlagBits>& slow,
                                                                            YieldBudget*& budget, int& budgeted)
{
    if (kind == kPopSleeper) {
        slow.Bind(slow_);
    }
    // While skips are off every push wakes a sleeper, as with tbb: then
    // yielding first only costs CPU (twice tbb's in the sparse cases).
    if (kind == kPopSleeper && skip_gate_.Off()) {
        budget = nullptr;
    }
    budgeted = budget != nullptr ? budget->Get() : kind == kFrontSleeper ? kFrontYields : 0;
    return slow.Get() ? std::max(budgeted, kMinYields) : budgeted;
}

// The sleep of Wait(), counted in sleepers_ under `kind`; a front sleeper
// whose HeavyBarrier() failed polls instead (PollFront()).
template <class T>
template <class Blocked, class IsAborted>
[[gnu::always_inline]] inline auto BoundedBlockingQueue<T>::SleepWait(uint64_t kind, std::condition_variable& cv,
                                                                      Blocked& blocked, IsAborted& aborted,
                                                                      Clock::time_point deadline,
                                                                      detail::SlowFlag<kSlowFlagBits>& slow,
                                                                      bool* signalled) -> Woken
{
    if (kind == kFrontSleeper && !detail::HeavyBarrier()) { // see Wake()
        return PollFront(cv, blocked, aborted, deadline);
    }
    std::unique_lock<std::mutex> lock(wait_mu_);
    Woken woken = Woken::kRetry;
    bool timed = true;
    while (blocked()) {
        if (aborted()) {
            woken = Woken::kAborted;
            break;
        }
        // Only a signal since this sleep began tells how soon it ran (see
        // kWakeStall); not one before a backstop timeout or spurious wakeup.
        const Clock::duration asleep = kind == kPopSleeper ? Clock::now().time_since_epoch() : Clock::duration::zero();
        const bool slept =
            kind == kPopSleeper ? SleepPop(lock, deadline, asleep, timed, signalled) : SleepUntil(cv, lock, deadline);
        if (!slept) {
            if (blocked()) {
                woken = aborted() ? Woken::kAborted : Woken::kTimeout;
            }
            break;
        }
        if (kind == kPopSleeper && !blocked()) {
            const Clock::duration at(pop_signalled_.load(std::memory_order_relaxed));
            if (at >= asleep) {
                slow.Set(Clock::now().time_since_epoch() - at > kWakeStall);
            }
        }
    }
    return woken;
}

// SleepUntil() on not_empty_, for at most kBackstop while a pop waiter
// spins and wakes may be skipped, counted in timed_pop_sleepers_
// meanwhile; tells skip_gate_ if items are still queued after that. Once
// such a sleep ends with none queued, `timed` is false: the caller's
// further sleeps are untimed, so that sleepers next to a consumer that
// stays counted as spinning (it does not get the CPU) do not wake every
// kBackstop while the queue is empty. A sleep begun `asleep` (under the
// lock), timed or not, sets *signalled if a pop sleeper was signalled
// since: the item this call then takes may be one whose wake was
// skipped (see Wake()), while the signal was for another. A timed sleep
// may report a timeout although it was signalled (wait_until() judges by
// the clock after the wait). Not after a timeout with no signal: passing
// wakes on then made bursts late next to starved consumers (BQ-47).
template <class T>
inline bool BoundedBlockingQueue<T>::SleepPop(std::unique_lock<std::mutex>& lock, Clock::time_point deadline,
                                              Clock::duration asleep, bool& timed, bool* signalled)
{
    const auto noteSignal = [this, &signalled, &asleep] {
        if (signalled != nullptr && Clock::duration(pop_signalled_.load(std::memory_order_relaxed)) >= asleep) {
            *signalled = true;
        }
    };
    if (!timed || pop_spinners_.load(std::memory_order_seq_cst) == 0 || skip_gate_.Off()) {
        IBMW_SELFDEV_BBQ_RACE_POINT(kAsleep); // under wait_mu_, as kAsleepTimed and kTimedWoken
        const bool woken = SleepUntil(not_empty_, lock, deadline);
        noteSignal();
        return woken;
    }
    struct Timed {
        std::atomic<uint64_t>& sleepers;
        explicit Timed(std::atomic<uint64_t>& s) : sleepers(s) { sleepers.fetch_add(1, std::memory_order_seq_cst); }
        ~Timed() { sleepers.fetch_sub(1, std::memory_order_seq_cst); }
    } counted{timed_pop_sleepers_};
    const Clock::time_point until = std::min(deadline, Clock::time_point(asleep) + kBackstop);
    IBMW_SELFDEV_BBQ_RACE_POINT(kAsleepTimed);
    const bool woken = SleepUntil(not_empty_, lock, until);
    IBMW_SELFDEV_BBQ_RACE_POINT(kTimedWoken);
    noteSignal();
    if (woken) {
        return true;
    }
    if (until == deadline) {
        return false;
    }
    if (EmptyNow()) {
        timed = false;
    } else {
        skip_gate_.Missed(head_.popped.load(std::memory_order_relaxed));
    }
    return true;
}

// The rest of Wait() for a front sleeper whose HeavyBarrier() failed: a
// waker's change may then go unseen when it is signalled, so re-check
// every kUnpairedPoll. Kept out of line: inlining it into Wait() (where
// it never runs) made 1P8C in the queue benchmark about 40% slower (GCC 11).
template <class T>
template <class Blocked, class IsAborted>
[[gnu::noinline]] auto BoundedBlockingQueue<T>::PollFront(std::condition_variable& cv, Blocked& blocked,
                                                          IsAborted& aborted, Clock::time_point deadline) -> Woken
{
    std::unique_lock<std::mutex> lock(wait_mu_);
    while (blocked()) {
        if (aborted()) {
            return Woken::kAborted;
        }
        const Clock::time_point until = std::min(deadline, Clock::now() + kUnpairedPoll);
        if (!SleepUntil(cv, lock, until) && until == deadline) {
            if (blocked()) {
                return aborted() ? Woken::kAborted : Woken::kTimeout;
            }
            break;
        }
    }
    return Woken::kRetry;
}

// False once the deadline has passed.
template <class T>
inline bool BoundedBlockingQueue<T>::SleepUntil(std::condition_variable& cv, std::unique_lock<std::mutex>& lock,
                                                Clock::time_point deadline)
{
    if (deadline == kNoDeadline) {
        cv.wait(lock);
        return true;
    }
    if constexpr (detail::kThreadSanitizer) {
        // A steady_clock wait is pthread_cond_clockwait, which GCC 11's
        // libtsan does not intercept (it then reports a false double lock).
        // Wait on the system clock (pthread_cond_timedwait) in steps of at
        // most 1 s and judge the deadline on the steady clock, so a system
        // clock jump delays the end by at most one step.
        const Clock::duration left = std::min<Clock::duration>(deadline - Clock::now(), std::chrono::seconds(1));
        cv.wait_until(lock, std::chrono::system_clock::now() + left);
        return Clock::now() < deadline;
    } else {
        return cv.wait_until(lock, deadline) == std::cv_status::no_timeout;
    }
}

// Sleep handshake. A sleeper counts itself in sleepers_ and then re-reads
// what it waits on (under wait_mu_); a waker changes that and
// then reads sleepers_, so one of them sees the other: the sleeper does
// not sleep, or the waker signals it. Pop and push sleepers wait on tail_
// and head_.popped, which only change by seq_cst writes, as sleepers_ is
// accessed. Front sleepers also wait on a lane's turn or head_turn, or a
// cell, written with release stores on every push and pop: there the
// waker puts LightBarrier() between its stores and the read of sleepers_,
// and the sleeper HeavyBarrier() after counting itself (if that fails,
// the sleeper does not rely on the signal and re-checks periodically).
// Wakes front sleepers and `n` sleepers of `kind`. A counted sleeper
// checks blocked() under wait_mu_: before the waker takes wait_mu_ (the
// sleeper is then inside wait() when signalled) or after the waker has
// released it (it then sees the waker's change, made before).
// One pop sleeper (n == 1, no front sleeper) is not woken while a pop
// waiter spins and a pop sleeper sleeps for at most kBackstop
// (timed_pop_sleepers_), unless skip_gate_ says no (an item of an earlier
// skip has been queued kSkipGrace, or a skip lately held an item back).
// A spinner leaves pop_spinners_ before it looks for an item (TryPopImpl,
// or blocked() under wait_mu_ once counted in sleepers_), a timed sleeper
// timed_pop_sleepers_ before it re-checks blocked() under wait_mu_; all
// seq_cst, like the pusher's ticket and its reads of the two counts, so
// if the pusher saw them counted they find an item: the spinner if it
// runs, the timed sleeper within kBackstop. That item may be another
// one: of an earlier skip, or one the timed sleeper was signalled for. So
// a consumer that took an item after waiting wakes a sleeper if items
// are left and skip_gate_ shows a skip of an item it may not have taken
// (PopUntil()); a signalled one also if its own item may be skipped, as
// the signal was then for another item. The pusher re-reads the counts
// after recording the skip (seq_cst, as the taker uncounts itself
// before it reads skip_gate_): a waiter it saw counted that took an item
// without seeing the skip has uncounted itself by then. Without that, a
// pusher preempted between the two left its item to the timed sleeper's
// kBackstop.
template <class T>
inline void BoundedBlockingQueue<T>::Wake(uint64_t kind, size_t n)
{
    const uint64_t w = sleepers_.load(std::memory_order_seq_cst);
    if ((w & (kind * kSleeperMask | kFrontSleeper * kSleeperMask)) == 0) {
        return;
    }
    if (kind == kPopSleeper && n == 1 && (w & kFrontSleeper * kSleeperMask) == 0 && SkipPopWake()) {
        return;
    }
    WakeSlow(w, kind, n);
}

// Whether the wake of one pop sleeper may be skipped (see Wake()).
template <class T>
inline bool BoundedBlockingQueue<T>::SkipPopWake()
{
    if (!PopWaitersCover()) {
        return false;
    }
    IBMW_SELFDEV_BBQ_RACE_POINT(kCovered);
    if (!skip_gate_.Skip(head_.popped.load(std::memory_order_relaxed), tail_.load(std::memory_order_relaxed))) {
        return false;
    }
    IBMW_SELFDEV_BBQ_RACE_POINT(kSkipped);
    return PopWaitersCover();
}

template <class T>
[[gnu::noinline]] void BoundedBlockingQueue<T>::WakeSlow(uint64_t w, uint64_t kind, size_t n)
{
    const bool signal = n != 0 && (w & kind * kSleeperMask) != 0;
    {
        std::lock_guard<std::mutex> lock(wait_mu_);
        // Under the lock, so that a pop sleeper this signals, which took it
        // before its sleep began and re-takes it after, sees a later time.
        if (signal && kind == kPopSleeper) {
            pop_signalled_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
        }
    }
    if ((w & kFrontSleeper * kSleeperMask) != 0) {
        progress_.notify_all();
    }
    if (signal) {
        std::condition_variable& cv = kind == kPopSleeper ? not_empty_ : not_full_;
        IBMW_SELFDEV_BBQ_RACE_POINT(kSignal);
        if (n > 1) {
            cv.notify_all();
        } else {
            cv.notify_one();
        }
    }
}

} // namespace IBMW_SELFDEV_BARRIER_NS
} // namespace ibmw::selfdev::concurrent
