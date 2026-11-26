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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <ratio>
#include <thread>
#include <type_traits>
#include <utility>

#include "ibmw_selfdev/concurrent/detail/adaptive_lock.h"
#include "ibmw_selfdev/concurrent/detail/asymmetric_barrier.h"

// A test executable may define this before including the header (in every
// file of it that does), to delay threads at points where races decide
// whether a wakeup is lost (see test/bounded_blocking_queue_race_test.cpp).
// Does nothing otherwise.
#ifndef IBMW_SELFDEV_BBQ_RACE_POINT
#define IBMW_SELFDEV_BBQ_RACE_POINT(name) static_cast<void>(0)
#endif

namespace ibmw::selfdev::concurrent {

namespace detail {
#if defined(__SANITIZE_THREAD__)
inline constexpr bool kThreadSanitizer = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
inline constexpr bool kThreadSanitizer = true;
#else
inline constexpr bool kThreadSanitizer = false;
#endif
#else
inline constexpr bool kThreadSanitizer = false;
#endif

// One wait's view of whether this thread gets little CPU, kept in a flag of
// a table that threads share (see BoundedBlockingQueue::slow_). A flag
// holds the mark of the thread that set it, or 0, so that a thread clears
// only its own.
template <int kBits>
class SlowFlag {
public:
    static_assert(kBits > 0 && kBits <= 16, "a flag index and a 7-bit mark from one hash");
    using Flags = std::atomic<uint8_t>[1 << kBits];

    // Thread ids are often addresses of thread structures a fixed stride
    // apart (0x103000 on the OHOS board), so mixed by murmur3's finalizer:
    // Fibonacci hashing put three such threads in two neighbouring flags of
    // 64 there.
    static uint64_t Mix(uint64_t id)
    {
        id = (id ^ (id >> 33)) * 0xFF51AFD7ED558CCDu;
        id = (id ^ (id >> 33)) * 0xC4CEB9FE1A85EC53u;
        return id ^ (id >> 33);
    }
    static uint64_t ThreadHash()
    {
        return Mix(static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id())));
    }

    // Picks the flag by the top bits of `hash`, the mark by the next 7.
    // Until bound, Get() is false and Set() does nothing.
    void Bind(Flags& flags, uint64_t hash = ThreadHash())
    {
        flag_ = &flags[hash >> (64 - kBits)];
        mark_ = static_cast<uint8_t>(0x80 | ((hash >> (64 - kBits - 7)) & 0x7F));
        slow_ = flag_->load(std::memory_order_relaxed) == mark_;
    }
    bool Get() const { return slow_; }
    void Set(bool slow)
    {
        if (flag_ == nullptr || slow == slow_) {
            return;
        }
        slow_ = slow;
        if (slow) {
            flag_->store(mark_, std::memory_order_relaxed);
        } else {
            uint8_t mine = mark_; // another thread's mark stays
            flag_->compare_exchange_strong(mine, 0, std::memory_order_relaxed);
        }
    }

private:
    std::atomic<uint8_t>* flag_ = nullptr;
    uint8_t mark_ = 0;
    bool slow_ = false;
};
} // namespace detail

// See IBMW_SELFDEV_BARRIER_NS in detail/asymmetric_barrier.h.
inline namespace IBMW_SELFDEV_BARRIER_NS {

/// Multi-producer multi-consumer FIFO queue with optional capacity bound.
/// Replaces tbb::concurrent_bounded_queue. Unlike TBB, Abort() does not throw
/// in waiting threads: blocking calls return false, and Abort() is sticky
/// until Reset().
/// Every item gets a ticket from one atomic counter and lives in lane
/// `ticket % kLanes`, so concurrent producers write to different memory and
/// take no lock. Consumers take tickets from a second counter, in order, and
/// also take no lock when T moves without throwing; otherwise they take
/// items under one short lock, so that a throwing move leaves the item in
/// the queue. A thread that has to wait for another one (queue empty or
/// full, the previous producer or consumer of a lane not done, or an item
/// still being written) spins briefly and then sleeps on a condition
/// variable; wakers only signal when a sleeper is registered.
/// A push may leave sleeping consumers asleep while another consumer is
/// spinning for an item (see Wake()), unless an item such a push left has
/// been queued for kSkipGrace (50 us). If the spinning consumers then do not
/// get the CPU (preempted, or at low priority), the item waits in the queue
/// until the next push, or until a sleeper re-checks after at most kBackstop
/// (10 ms) if that sleeper gets the CPU; once such an item has waited
/// kHeldBack (1 ms), pushes wake sleepers for kSkipOff (1 s). A consumer
/// thread that finds it gets little CPU keeps yielding instead of sleeping
/// (kMinYields), so that wakes go to consumers that run. As with tbb, a
/// consumer woken for an item that then does not get the CPU delays that
/// item until it runs.
/// T's constructors, move operations and destructor run while the calling
/// thread holds its place in a lane, so they must not use the same queue.
/// Memory: kLanes blocks of kBlockSlots cells (8 x 16 x sizeof(T), plus a
/// state byte per cell) are allocated up front, and each lane keeps at most
/// one drained block for reuse.
template <class T>
class BoundedBlockingQueue {
public:
    static constexpr size_t kUnbounded = std::numeric_limits<size_t>::max();

    /// A capacity of 0 is treated as 1.
    explicit BoundedBlockingQueue(size_t capacity = kUnbounded) : capacity_(Normalize(capacity))
    {
        detail::RegisterMembarrier();
        size_t made = 0;
        try {
            for (; made < kLanes; ++made) {
                Block* b = new Block;
                lanes_[made].tail_block = b;
                lanes_[made].head_block = b;
            }
        } catch (...) {
            for (size_t k = 0; k < made; ++k) {
                delete lanes_[k].head_block;
            }
            throw;
        }
    }

    BoundedBlockingQueue(const BoundedBlockingQueue&) = delete;
    BoundedBlockingQueue& operator=(const BoundedBlockingQueue&) = delete;

    /// No thread may use the queue while it is destroyed.
    ~BoundedBlockingQueue()
    {
        size_t passed = 0;
        while (TakeFront([](T&) noexcept {}, passed, nullptr) == Front::kItem) {
        }
        for (Lane& ln : lanes_) {
            for (Block* b = ln.head_block; b != nullptr;) {
                delete std::exchange(b, b->next.load(std::memory_order_relaxed));
            }
            delete ln.spare.load(std::memory_order_relaxed);
        }
    }

    /// Blocks while the queue is full. Returns false (value untouched) once
    /// aborted, also when Reset() follows the Abort() before this call wakes.
    bool Push(const T& value) { return Emplace(value); }
    bool Push(T&& value) { return Emplace(std::move(value)); }

    template <class... Args>
    bool Emplace(Args&&... args)
    {
        const uint64_t epoch = abort_.load(std::memory_order_seq_cst);
        while (true) {
            switch (TryEmplaceImpl(std::forward<Args>(args)...)) {
                case PushResult::kPushed:
                    return true;
                case PushResult::kAborted:
                    return false;
                case PushResult::kFull:
                    break;
            }
            if (Wait(kPushSleeper, [this] { return Full(); }, epoch, kNoDeadline) != Woken::kRetry) {
                return false;
            }
        }
    }

    /// Returns false when the queue is full or aborted; the value is untouched.
    /// A push whose constructor threw keeps its slot until a consumer steps
    /// over it.
    bool TryPush(const T& value) { return TryEmplace(value); }
    bool TryPush(T&& value) { return TryEmplace(std::move(value)); }

    template <class... Args>
    bool TryEmplace(Args&&... args)
    {
        return TryEmplaceImpl(std::forward<Args>(args)...) == PushResult::kPushed;
    }

    /// Blocks until an item can be taken. Returns false (out untouched) once
    /// aborted, also when Reset() follows the Abort() before this call wakes.
    bool Pop(T& out) { return PopUntil(out, kNoDeadline); }

    /// Like Pop() but gives up at `timeout`; every wait inside, including one
    /// for an item still being written, ends by then. duration::max() (or any
    /// timeout past the clock's range) waits without limit.
    template <class Rep, class Period>
    bool PopFor(T& out, std::chrono::duration<Rep, Period> timeout)
    {
        return PopUntil(out, DeadlineAfter(timeout));
    }

    /// Returns false when the queue is empty. Still works after Abort() so
    /// remaining items can be drained.
    /// The oldest item may not be ready yet: its producer is still writing it
    /// (that Push has not returned), or the consumer of the item kLanes places
    /// ahead of it is still moving that one out. When T moves without
    /// throwing, TryPop() then takes the oldest ticket anyway and waits for
    /// that thread (briefly spinning, then sleeping; also after Abort(), as
    /// the ticket is already its own), which is usually a few nanoseconds.
    /// Otherwise it returns false without waiting; items behind the oldest
    /// stay queued (FIFO by ticket), so Size() may be non-zero then.
    bool TryPop(T& out) { return TryPopImpl(out, nullptr) == Front::kItem; }

    /// Wakes every blocked Push/Pop (they return false). Later blocking calls
    /// return false immediately until Reset().
    void Abort()
    {
        for (uint64_t s = abort_.load(std::memory_order_seq_cst);
             (s & 1) == 0 && !abort_.compare_exchange_weak(s, s + 1, std::memory_order_seq_cst);) {
        }
        {
            std::lock_guard<std::mutex> lock(wait_mu_);
        }
        not_empty_.notify_all();
        not_full_.notify_all();
        progress_.notify_all();
    }

    /// Clears the aborted state; queued items are kept. Calls that were
    /// blocked when Abort() came still return false.
    void Reset()
    {
        for (uint64_t s = abort_.load(std::memory_order_seq_cst);
             (s & 1) != 0 && !abort_.compare_exchange_weak(s, s + 1, std::memory_order_seq_cst);) {
        }
    }

    bool Aborted() const { return (abort_.load(std::memory_order_seq_cst) & 1) != 0; }

    /// A capacity of 0 is treated as 1. Growing wakes blocked producers.
    void SetCapacity(size_t capacity)
    {
        capacity_.store(Normalize(capacity), std::memory_order_seq_cst);
        {
            std::lock_guard<std::mutex> lock(wait_mu_);
        }
        not_full_.notify_all();
    }

    size_t Capacity() const { return capacity_.load(std::memory_order_seq_cst); }

    /// Includes items whose producer is still writing them, not items a
    /// consumer is taking out.
    size_t Size() const
    {
        // popped first, tail last, so pushed - popped never wraps. A consumer
        // uncounts a skipped ticket just after passing it, so live - skipped
        // can briefly be negative: clamped.
        const uint64_t popped = head_.popped.load(std::memory_order_seq_cst);
        const uint64_t skipped = skipped_.load(std::memory_order_seq_cst);
        const uint64_t pushed = tail_.load(std::memory_order_seq_cst);
        const uint64_t live = pushed - popped;
        return live > skipped ? static_cast<size_t>(live - skipped) : 0;
    }

    bool Empty() const { return Size() == 0; }

    /// Drops all items (waiting for pushes already in progress to finish
    /// writing theirs) and wakes blocked producers.
    void Clear()
    {
        const uint64_t target = tail_.load(std::memory_order_seq_cst);
        while (head_.popped.load(std::memory_order_seq_cst) < target) {
            size_t passed = 0;
            const Front front = TakeFront([](T&) noexcept {}, passed, nullptr);
            if (passed != 0) {
                OnPopped(passed);
            }
            if (front == Front::kNotReady) {
                WaitFront(head_.popped.load(std::memory_order_seq_cst), kIgnoreAbort, kNoDeadline);
            }
        }
        {
            std::lock_guard<std::mutex> lock(wait_mu_);
        }
        not_full_.notify_all();
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr Clock::time_point kNoDeadline = Clock::time_point::max();
    // Ticket t goes to lane t % kLanes, at lane index t / kLanes. Eight lanes
    // let eight producers write at once without sharing cache lines.
    static constexpr size_t kLanes = 8;
    // Cells per block; a lane allocates one block per kBlockSlots of its items
    // at most, and recycles drained blocks through Lane::spare.
    static constexpr size_t kBlockSlots = 16;
    // Before sleeping, a waiting thread (in Pop, or in Push on a full queue)
    // pause-spins, then yields. Bounded, so a preempted thread it waits for
    // (even on the same CPU under SCHED_FIFO) soon gets the CPU back. While a
    // consumer sleeps, each push pays a futex wake: on the OHOS board (HongMeng
    // kernel) that was most of a producer's time with 1 producer and 8
    // consumers. Up to kWaitYields yields, and mostly no wake while a
    // consumer spins (see Wake()), made 1P8C 2 to 3 times as fast as a fixed 4
    // yields. But a yield there costs about 3 us of CPU, wasted when no item
    // comes: the number of yields adapts (see YieldBudget), so that consumers
    // fed every 20 or 200 us use about as much CPU as tbb's, which sleep at
    // once (the sparse cases in queue_bench).
    static constexpr int kWaitSpins = 64;
    static constexpr int kWaitYields = 16;
    // Fewest yields a pop waiter makes on a thread that gets little CPU
    // (preempted, or at low priority): one whose last yield took over
    // kYieldStall, or which ran over kWakeStall after the last pop wake when
    // it woke from a sleep. It takes long over them, so it is mostly yielding
    // rather than asleep, and wakes go to sleepers that run; with no yields it
    // would sleep whenever it got the CPU and take wakes it cannot act on soon.
    // Per thread and queue (see slow_), not a floor of the shared budget: that
    // cost the sparse cases in queue_bench 10 to 25% more CPU on the OHOS board.
    static constexpr int kMinYields = 4;
    static constexpr Clock::duration kYieldStall = std::chrono::microseconds(50);
    static constexpr Clock::duration kWakeStall = std::chrono::milliseconds(1);
    // log2 of the number of flags in slow_.
    static constexpr int kSlowFlagBits = 6;
    // How long a pop sleeper sleeps at most while a pop waiter spins, so that
    // an item whose wake was skipped is taken that soon even if no spinner
    // gets the CPU (see Wake()).
    static constexpr Clock::duration kBackstop = std::chrono::milliseconds(10);
    // How long after a skipped wake pushes may still skip theirs while its
    // item is queued, for spinners that are about to take it (see SkipGate).
    // Skipping only while no such item was queued made consumers fed every
    // 20 us use about 1.5 times as much CPU on the OHOS board (the sparse
    // cases in queue_bench).
    static constexpr Clock::duration kSkipGrace = std::chrono::microseconds(50);
    // How long after its skipped wake an item in the queue counts as held back,
    // not just about to be taken by a spinner that runs (see SkipGate).
    static constexpr Clock::duration kHeldBack = std::chrono::milliseconds(1);
    // How long no wake is skipped after a skipped one held an item back (see
    // SkipGate); meanwhile pop waiters yield only as kMinYields says (see
    // Wait()).
    static constexpr Clock::duration kSkipOff = std::chrono::seconds(1);
    // A front wait is for a thread in the middle of a push or pop, which is
    // nearly always running (e.g. allocating a block) and done within these
    // yields. Sleeping there instead would cost a HeavyBarrier() and make
    // every push and pop take WakeSlow() while it sleeps, slowing the thread
    // waited for: with 8 producers that fed on itself.
    static constexpr int kFrontYields = 64;
    // Re-check period of a front sleeper whose HeavyBarrier() failed.
    static constexpr Clock::duration kUnpairedPoll = std::chrono::milliseconds(1);
    // abort_ never reaches this value; for waits that ignore Abort().
    static constexpr uint64_t kIgnoreAbort = std::numeric_limits<uint64_t>::max();
    // Units of sleepers_, one 21-bit count per kind, so that a waker reads
    // one word: Pop() on an empty queue, Push() on a full one, and any wait
    // for another thread at a lane (front).
    static constexpr uint64_t kPopSleeper = 1;
    static constexpr uint64_t kPushSleeper = uint64_t{1} << 21;
    static constexpr uint64_t kFrontSleeper = uint64_t{1} << 42;
    static constexpr uint64_t kSleeperMask = (uint64_t{1} << 21) - 1;
    // Set in Lane::head_turn while TakeHeld() holds the lane.
    static constexpr uint64_t kBusy = uint64_t{1} << 63;
    // Consumers can only give a ticket back under a lock; without one, taking
    // the item out of its cell must not throw.
    static constexpr bool kTicketedPop =
        std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>;

    enum : uint8_t { kEmpty = 0, kFull = 1, kSkipped = 2 };

    struct Cell {
        alignas(T) unsigned char storage[sizeof(T)];
        // kEmpty -> kFull (item published) or kSkipped (its push threw).
        std::atomic<uint8_t> state{kEmpty};
        T* Item() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
    };

    struct Block {
        std::atomic<Block*> next{nullptr};
        Cell cells[kBlockSlots];
    };

    struct Lane {
        // Producer side. Producers of a lane write in ticket order: the one
        // whose lane index equals `turn` owns tail_block / tail_seq. turn > i
        // means the push of lane index i is finished (item or skipped).
        alignas(64) std::atomic<uint64_t> turn{0};
        Block* tail_block = nullptr;
        uint64_t tail_seq = 0; // block number (lane index / kBlockSlots) of tail_block
        // Consumer side: head_turn is the lane index of the next item to take;
        // the consumer that owns it (see TakeHeld()), or without kTicketedPop
        // the holder of head_.mu, uses the rest.
        alignas(64) std::atomic<uint64_t> head_turn{0};
        Block* head_block = nullptr;
        uint64_t head_seq = 0;
        // One drained block kept for reuse; exchanged by both sides.
        std::atomic<Block*> spare{nullptr};
    };

    enum class PushResult { kPushed, kFull, kAborted };
    enum class Front { kItem, kEmpty, kNotReady };
    enum class Slot { kItem, kSkipped, kNotReady };
    enum class Woken { kRetry, kAborted, kTimeout };

    // For a consumer that may wait at the front: until abort_ leaves `epoch`
    // (never with kIgnoreAbort) or the deadline passes; `woken` says why it
    // stopped waiting.
    struct Hold {
        uint64_t epoch;
        Clock::time_point deadline;
        Woken woken = Woken::kRetry;
    };

    // Yields a pop or push waiter makes before it sleeps: more while waits
    // end during them or the spins before, fewer (down to none) while they
    // do not, so that waits too long to spin through soon cost little CPU.
    // Shared by the waiters of one kind; a lost update only shifts the count
    // by one or two. Waits that end in yields beyond it (kMinYields) are no
    // hits: else waiters that get little CPU, as all do on a loaded machine,
    // keep every waiter yielding.
    class YieldBudget {
    public:
        int Get() const { return n_.load(std::memory_order_relaxed); }
        void Hit()
        {
            const int n = Get();
            if (n < kWaitYields) {
                n_.store(std::min(n + 2, kWaitYields), std::memory_order_relaxed);
            }
        }
        void Miss()
        {
            const int n = Get();
            if (n > 0) {
                n_.store(n - 1, std::memory_order_relaxed);
            }
        }

    private:
        std::atomic<int> n_{kWaitYields};
    };

    // Whether a pop wake may be skipped for a spinning consumer: yes, unless
    // an item whose wake was skipped has been queued since a skip kSkipGrace
    // ago, so spinners are not taking items, or a skip lately held an item
    // back, i.e. its item was still queued kHeldBack after the skip when a
    // wake (Skip()) or the end of a timed pop sleeper's kBackstop (Missed())
    // found it; then not for kSkipOff. An item still queued for other reasons
    // (a producer preempted while writing an earlier one, a backlog, a loaded
    // machine) can also turn skips off: that only costs wakes. Racing skips
    // can pair one's end_ with the other's at_; that only makes one
    // misjudged.
    class SkipGate {
    public:
        // Records a skip of the wake for an item pushed while `popped` items
        // were taken and `tail` tickets handed out; false while skips are off
        // or an item of an earlier skip has been queued kSkipGrace. The caller
        // may wake after all (see Wake()); the item then only counts as
        // outstanding, which costs a pass-on or turns skips off sooner.
        bool Skip(uint64_t popped, uint64_t tail)
        {
            const Clock::rep now = Now();
            if (now < off_until_.load(std::memory_order_relaxed)) {
                return false;
            }
            const bool outstanding = Outstanding(popped); // spinners have not taken it yet
            if (outstanding && now - at_.load(std::memory_order_relaxed) >= kGrace) {
                TurnOffIfHeldBack(now);
                return false;
            }
            // The latest skip's tail_, also when racing skips store out of order;
            // also within the grace, so that this item counts as outstanding too.
            // seq_cst: see Wake().
            uint64_t end = end_.load(std::memory_order_seq_cst);
            while (end < tail && !end_.compare_exchange_weak(end, tail, std::memory_order_seq_cst)) {
            }
            if (!outstanding) {
                at_.store(now, std::memory_order_relaxed);
            }
            return true;
        }
        // Whether an item whose wake was skipped may be queued after `popped`
        // items were taken.
        bool Outstanding(uint64_t popped) const { return popped < end_.load(std::memory_order_seq_cst); }
        bool Off() const { return Now() < off_until_.load(std::memory_order_relaxed); }
        // Called by a pop sleeper whose kBackstop ended with `popped` items taken.
        void Missed(uint64_t popped)
        {
            if (Outstanding(popped)) {
                TurnOffIfHeldBack(Now());
            }
        }

    private:
        static Clock::rep Now() { return Clock::now().time_since_epoch().count(); }
        void TurnOffIfHeldBack(Clock::rep now)
        {
            if (now - at_.load(std::memory_order_relaxed) >= kHeld) {
                off_until_.store(now + kOff, std::memory_order_relaxed);
            }
        }
        static constexpr Clock::rep kGrace = kSkipGrace.count();
        static constexpr Clock::rep kHeld = kHeldBack.count();
        static constexpr Clock::rep kOff = kSkipOff.count();
        // tail_ at the last skip, and when the first skip made with no item of
        // an earlier one queued was.
        std::atomic<uint64_t> end_{0};
        std::atomic<Clock::rep> at_{0};
        // Clock::rep before which no wake is skipped.
        std::atomic<Clock::rep> off_until_{0};
    };

    static size_t Normalize(size_t capacity) { return capacity == 0 ? 1 : capacity; }
    static size_t Index(uint64_t laneIndex) { return static_cast<size_t>(laneIndex % kBlockSlots); }

    template <class... Args>
    PushResult TryEmplaceImpl(Args&&... args)
    {
        if ((abort_.load(std::memory_order_seq_cst) & 1) != 0) {
            return PushResult::kAborted;
        }
        uint64_t ticket;
        if (!Claim(ticket)) {
            return PushResult::kFull;
        }
        Publish(ticket, std::forward<Args>(args)...);
        return PushResult::kPushed;
    }

    // Takes the next ticket unless the queue is full.
    bool Claim(uint64_t& ticket);
    // Writes the item for `ticket`.
    template <class... Args>
    void Publish(uint64_t ticket, Args&&... args);
    // Under the lane turn: the cell for lane index li.
    Cell& ProducerCell(Lane& ln, uint64_t li);

    // Consumer side, see detail/bounded_blocking_queue_take.h.
    Front TryPopImpl(T& out, Hold* hold);
    bool PopUntil(T& out, Clock::time_point deadline);

    // A push signals one pop sleeper (see Publish() and Wake()). If that was
    // this call and it gives up (deadline, Abort() or an exception) without
    // an item, e.g. because the oldest item is still being written, the other
    // pop sleepers would sleep with items queued: pass the signal on. Like a
    // push, read sleepers_ after seeing the queue non-empty; tail_ and
    // head_.popped are seq_cst too, so a pop sleeper counted after that read
    // finds items (or a consumer took them) and does not sleep.
    bool GiveUp()
    {
        if (!EmptyNow()) {
            Wake(kPopSleeper, 1);
        }
        return false;
    }

    template <class Take>
    Front TakeFront(Take&& take, size_t& passed, Hold* hold);
    template <class Take>
    Front TakeHeld(Take& take, size_t& passed, Hold& hold);
    [[gnu::always_inline]] bool AwaitLaneOwner(Lane& ln, uint64_t li, uint64_t& ticket);
    [[gnu::always_inline]] bool AwaitSlot(Lane& ln, uint64_t li, Cell*& cell, Slot& slot, size_t& passed, Hold& hold);
    template <class Take>
    Front TakeClaimed(Take& take, size_t& passed);

    // By the owner of lane ln for li, after the ticket is removed: hands the
    // item (if any) to take() and the lane to the next consumer.
    template <class Take>
    void TakeSlot(Take& take, Lane& ln, uint64_t li, Slot slot, Cell* cell) noexcept
    {
        if (slot == Slot::kItem) {
            T* p = cell->Item();
            take(*p);
            p->~T();
        } else {
            skipped_.fetch_sub(1, std::memory_order_relaxed);
        }
        ln.head_turn.store(li + 1, std::memory_order_release);
    }

    // TakeHeld() lets go of lane ln without having removed anything.
    void LetGo(Lane& ln, uint64_t li)
    {
        uint64_t busy = li | kBusy;
        ln.head_turn.compare_exchange_strong(busy, li, std::memory_order_release, std::memory_order_relaxed);
        OnPopped(0);
    }

    // Whether `ticket` has been handed to a producer. tail_ only grows, so a
    // ticket below a value once read is; head_.tail_seen keeps that value and
    // spares consumers a read of tail_, a line producers keep writing.
    bool Pending(uint64_t ticket)
    {
        if (ticket < head_.tail_seen.load(std::memory_order_relaxed)) {
            return true;
        }
        const uint64_t tail = tail_.load(std::memory_order_seq_cst);
        if (ticket >= tail) {
            return false;
        }
        head_.tail_seen.store(tail, std::memory_order_relaxed);
        return true;
    }

    template <class Take>
    Front PopFrontLocked(Take& take, size_t& passed);
    Slot Probe(Lane& ln, uint64_t li, Cell*& cell);

    bool EmptyNow() const
    {
        return head_.popped.load(std::memory_order_seq_cst) == tail_.load(std::memory_order_seq_cst);
    }

    bool Full() const
    {
        const uint64_t popped = head_.popped.load(std::memory_order_seq_cst);
        const uint64_t pushed = tail_.load(std::memory_order_seq_cst);
        return pushed - popped >= capacity_.load(std::memory_order_seq_cst);
    }

    Woken WaitFront(uint64_t t, uint64_t epoch, Clock::time_point deadline);

    // Waiting and waking, see detail/bounded_blocking_queue_wait.h.
    template <class Rep, class Period>
    static Clock::time_point DeadlineAfter(std::chrono::duration<Rep, Period> timeout);
    template <class Blocked>
    Woken Wait(uint64_t kind, Blocked blocked, uint64_t epoch, Clock::time_point deadline, bool* signalled = nullptr);
    template <class Blocked, class IsAborted>
    [[gnu::always_inline]] bool SpinWait(uint64_t kind, Blocked& blocked, IsAborted& aborted,
                                         Clock::time_point deadline, detail::SlowFlag<kSlowFlagBits>& slow,
                                         Woken& woken);
    [[gnu::always_inline]] int YieldsAfterSpins(uint64_t kind, detail::SlowFlag<kSlowFlagBits>& slow,
                                                YieldBudget*& budget, int& budgeted);
    template <class Blocked, class IsAborted>
    [[gnu::always_inline]] Woken SleepWait(uint64_t kind, std::condition_variable& cv, Blocked& blocked,
                                           IsAborted& aborted, Clock::time_point deadline,
                                           detail::SlowFlag<kSlowFlagBits>& slow, bool* signalled);
    bool SleepPop(std::unique_lock<std::mutex>& lock, Clock::time_point deadline, Clock::duration asleep, bool& timed,
                  bool* signalled);
    template <class Blocked, class IsAborted>
    [[gnu::noinline]] Woken PollFront(std::condition_variable& cv, Blocked& blocked, IsAborted& aborted,
                                      Clock::time_point deadline);
    static bool SleepUntil(std::condition_variable& cv, std::unique_lock<std::mutex>& lock, Clock::time_point deadline);
    void Wake(uint64_t kind, size_t n);
    bool SkipPopWake();

    // Whether a pop waiter spins and a pop sleeper sleeps for at most
    // kBackstop.
    bool PopWaitersCover() const
    {
        return pop_spinners_.load(std::memory_order_seq_cst) != 0 &&
               timed_pop_sleepers_.load(std::memory_order_seq_cst) != 0;
    }

    [[gnu::noinline]] void WakeSlow(uint64_t w, uint64_t kind, size_t n);

    // After consumers removed `passed` tickets, or let go of a lane.
    void OnPopped(size_t passed)
    {
        detail::LightBarrier();
        Wake(kPushSleeper, passed);
    }

    static Block* TakeSpare(Lane& ln)
    {
        Block* b = ln.spare.exchange(nullptr, std::memory_order_acquire);
        if (b == nullptr) {
            return new Block;
        }
        b->next.store(nullptr, std::memory_order_relaxed);
        for (Cell& c : b->cells) {
            c.state.store(kEmpty, std::memory_order_relaxed);
        }
        return b;
    }

    static void Recycle(Lane& ln, Block* b) noexcept { delete ln.spare.exchange(b, std::memory_order_acq_rel); }

    struct alignas(64) Head {
        // Only used without kTicketedPop.
        detail::AdaptiveMutex mu;
        // Next ticket for consumers. Read anywhere (Size(), the sleep
        // handshake, a producer that finds the queue full).
        std::atomic<uint64_t> popped{0};
        std::atomic<uint64_t> tail_seen{0};
    };

    Head head_;
    // Next ticket to hand out.
    alignas(64) std::atomic<uint64_t> tail_{0};
    // Read by producers on every push; written rarely.
    alignas(64) std::atomic<size_t> capacity_;
    // Even: running; odd: aborted. Abort() and Reset() each add one, so a
    // blocked call sees any Abort() since it started.
    std::atomic<uint64_t> abort_{0};
    // Tickets in [popped, tail) whose push threw.
    std::atomic<uint64_t> skipped_{0};
    // Bounded mode only: a value head_.popped had, refreshed when the queue
    // looks full by it. Written by producers, so kept off the line above.
    alignas(64) std::atomic<uint64_t> popped_cache_{0};
    Lane lanes_[kLanes];
    // Read after every push / pop; written by threads going to sleep.
    alignas(64) std::atomic<uint64_t> sleepers_{0};
    // Pop waiters spinning; read by Wake() when there are pop sleepers.
    std::atomic<uint64_t> pop_spinners_{0};
    // Pop sleepers in SleepPop()'s timed sleep; read by Wake() likewise.
    std::atomic<uint64_t> timed_pop_sleepers_{0};
    // Written by Wake() while pop waiters spin and sleep, and by pop sleepers.
    SkipGate skip_gate_;
    // Clock::rep of the last signal to pop sleepers; read by woken ones.
    std::atomic<Clock::rep> pop_signalled_{0};
    // Sleeping only; never held together with head_.mu.
    alignas(64) std::mutex wait_mu_;
    YieldBudget pop_yields_;
    YieldBudget push_yields_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;
    // A lane turn, a lane head_turn or head_.popped moved.
    std::condition_variable progress_;
    // Pop waiters' threads that get little CPU (see kMinYields): one flag per
    // hash of the thread id, holding the mark of the thread that set it (0:
    // none), so that a thread clears only its own (see detail::SlowFlag).
    // Two such threads that share a flag take it in turns. A mark outlives
    // its thread: one that reuses the id inherits it, for one wait. Per
    // queue: a thread finds out anew at each. Not a thread_local: where TLS
    // is emulated (OHOS: a call to __emutls_get_address per access), one
    // made queue/4P4C/unbounded/std::function in queue_bench about 10%
    // slower on the board.
    alignas(64) std::atomic<uint8_t> slow_[1 << kSlowFlagBits] = {};
};

} // namespace IBMW_SELFDEV_BARRIER_NS
} // namespace ibmw::selfdev::concurrent

#include "ibmw_selfdev/concurrent/detail/bounded_blocking_queue_push.h"
#include "ibmw_selfdev/concurrent/detail/bounded_blocking_queue_take.h"
#include "ibmw_selfdev/concurrent/detail/bounded_blocking_queue_wait.h"
