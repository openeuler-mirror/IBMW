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

#include "observability/comm_trace.h"

#include "engine/transport/internal/comm_trace_send_overlay.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace ibmw::runtime::core::observability::comm_trace {
namespace {

constexpr size_t INVALID_RING = kMaxThreadRings;
constexpr size_t NO_RING_AVAILABLE = kMaxThreadRings + 1;
// Each span is stored as an enter event followed by its exit event.
constexpr size_t EVENTS_PER_SPAN = 2;
// SplitMix64 finalizer shifts and multipliers.
constexpr int MIX_SHIFT_FIRST = 30;
constexpr int MIX_SHIFT_SECOND = 27;
constexpr int MIX_SHIFT_FINAL = 31;
constexpr uint64_t MIX_MULTIPLIER_FIRST = 0xbf58476d1ce4e5b9ULL;
constexpr uint64_t MIX_MULTIPLIER_SECOND = 0x94d049bb133111ebULL;

enum class SlotState : uint8_t { FREE = 0, INITIALIZING = 1, ACTIVE = 2, RETIRED = 3 };

static_assert(std::atomic<uint8_t>::is_always_lock_free);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<SlotState>::is_always_lock_free);
static_assert(std::atomic<RuntimeMode>::is_always_lock_free);
static_assert(std::atomic<ClockForTest>::is_always_lock_free);

struct ThreadRing final {
    std::array<Event, kCapacity> events{};
    std::atomic<uint64_t> readPosition{0};
    std::atomic<uint64_t> writePosition{0};
    std::atomic<uint64_t> dropCount{0};
    std::atomic<uint64_t> generation{0};
    std::atomic<SlotState> state{SlotState::FREE};
};

struct ThreadState final {
    size_t ringIndex{INVALID_RING};
    uint64_t ringGeneration{0};
    uint64_t registryEpoch{0};
    uint64_t zeroTokenSampleSequence{0};
    uint64_t unregisteredDropCount{0};

    ~ThreadState() noexcept;
};

std::array<ThreadRing, kMaxThreadRings> rings;
std::atomic<uint64_t> total_drop_count{0};
std::atomic<uint64_t> registry_drop_count{0};
std::atomic<uint64_t> registry_epoch{1};
std::atomic<RuntimeMode> runtime_mode{RuntimeMode::off};
std::atomic_flag registry_and_drain_guard = ATOMIC_FLAG_INIT;
thread_local uint64_t current_callback_registration_id = 0;

class BlockingGuard final {
public:
    BlockingGuard() noexcept
    {
        while (registry_and_drain_guard.test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }
    ~BlockingGuard() noexcept { registry_and_drain_guard.clear(std::memory_order_release); }
};

class TryGuard final {
public:
    TryGuard() noexcept : acquired_(!registry_and_drain_guard.test_and_set(std::memory_order_acquire)) {}
    ~TryGuard() noexcept
    {
        if (acquired_) {
            registry_and_drain_guard.clear(std::memory_order_release);
        }
    }
    explicit operator bool() const noexcept { return acquired_; }

private:
    bool acquired_;
};

uint64_t SteadyClockNanoseconds() noexcept
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::atomic<ClockForTest> clock_source{&SteadyClockNanoseconds};

RuntimeMode ParseMode(const char* value) noexcept
{
    if (value == nullptr) {
        return RuntimeMode::off;
    }
    if (std::strcmp(value, "full") == 0) {
        return RuntimeMode::full;
    }
    if (std::strcmp(value, "sampled") == 0) {
        return RuntimeMode::sampled;
    }
    return RuntimeMode::off;
}

uint64_t MixToken(uint64_t value) noexcept
{
    value ^= value >> MIX_SHIFT_FIRST;
    value *= MIX_MULTIPLIER_FIRST;
    value ^= value >> MIX_SHIFT_SECOND;
    value *= MIX_MULTIPLIER_SECOND;
    return value ^ (value >> MIX_SHIFT_FINAL);
}

ThreadState& LocalState() noexcept
{
    thread_local ThreadState state;
    const uint64_t epoch = registry_epoch.load(std::memory_order_acquire);
    if (state.registryEpoch != epoch) {
        state = ThreadState{};
        state.registryEpoch = epoch;
    }
    return state;
}

void RetireRing(ThreadState& owner) noexcept
{
    if (owner.ringIndex >= kMaxThreadRings) {
        return;
    }
    BlockingGuard guard;
    ThreadRing& ring = rings[owner.ringIndex];
    if (ring.generation.load(std::memory_order_relaxed) != owner.ringGeneration ||
        ring.state.load(std::memory_order_acquire) != SlotState::ACTIVE) {
        return;
    }
    ring.state.store(SlotState::RETIRED, std::memory_order_release);
    const uint64_t read = ring.readPosition.load(std::memory_order_acquire);
    const uint64_t write = ring.writePosition.load(std::memory_order_acquire);
    if (read == write) {
        ring.state.store(SlotState::FREE, std::memory_order_release);
    }
}

ThreadState::~ThreadState() noexcept
{
    if (registryEpoch ==
        ::ibmw::runtime::core::observability::comm_trace::registry_epoch.load(std::memory_order_acquire)) {
        RetireRing(*this);
    }
}

bool ShouldRecord(RuntimeMode currentMode, uint64_t token) noexcept
{
    if (currentMode == RuntimeMode::full) {
        return true;
    }
    if (currentMode != RuntimeMode::sampled) {
        return false;
    }
    if (token == 0) {
        token = LocalState().zeroTokenSampleSequence++;
    }
    return (MixToken(token) & 3U) == 0;
}

size_t AcquireRing(ThreadState& state) noexcept
{
    if (state.ringIndex < kMaxThreadRings) {
        return state.ringIndex;
    }
    state.ringIndex = INVALID_RING;
    BlockingGuard guard;
    for (size_t i = 0; i < kMaxThreadRings; ++i) {
        SlotState expected = SlotState::FREE;
        if (rings[i].state.compare_exchange_strong(expected, SlotState::INITIALIZING, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
            ThreadRing& ring = rings[i];
            const uint64_t generation = ring.generation.fetch_add(1, std::memory_order_relaxed) + 1;
            ring.readPosition.store(0, std::memory_order_relaxed);
            ring.writePosition.store(0, std::memory_order_relaxed);
            ring.dropCount.store(0, std::memory_order_relaxed);
            state.ringIndex = i;
            state.ringGeneration = generation;
            ring.state.store(SlotState::ACTIVE, std::memory_order_release);
            return i;
        }
    }
    state.ringIndex = NO_RING_AVAILABLE;
    return state.ringIndex;
}

void RecordDrop(ThreadState& state, ThreadRing* ring) noexcept
{
    total_drop_count.fetch_add(1, std::memory_order_relaxed);
    if (ring != nullptr) {
        ring->dropCount.fetch_add(1, std::memory_order_relaxed);
    } else {
        ++state.unregisteredDropCount;
        registry_drop_count.fetch_add(1, std::memory_order_relaxed);
    }
}

bool HasCapacity(const ThreadRing& ring, uint64_t writePosition, size_t required) noexcept
{
    const uint64_t readPosition = ring.readPosition.load(std::memory_order_acquire);
    return writePosition >= readPosition && writePosition - readPosition <= kCapacity - required;
}

bool IsValidPair(EventKind enter, EventKind exit) noexcept
{
    return (enter == EventKind::publish_enter && exit == EventKind::publish_return) ||
           (enter == EventKind::callback_enter && exit == EventKind::callback_exit);
}

void EnqueueSpan(size_t ringIndex, EventKind enter, EventKind exit, uint64_t startTimestampNs, uint64_t token,
                 uint32_t topicHash, uint16_t driverHash) noexcept
{
    ThreadState& state = LocalState();
    ThreadRing& ring = rings[ringIndex];
    if (!IsValidPair(enter, exit)) {
        RecordDrop(state, &ring);
        return;
    }
    const uint64_t writePosition = ring.writePosition.load(std::memory_order_relaxed);
    if (!HasCapacity(ring, writePosition, EVENTS_PER_SPAN)) {
        RecordDrop(state, &ring);
        return;
    }
    const uint64_t endTimestampNs = clock_source.load(std::memory_order_relaxed)();
    ring.events[writePosition % kCapacity] = Event{startTimestampNs, token, topicHash, driverHash, enter, {}};
    ring.events[(writePosition + 1) % kCapacity] = Event{endTimestampNs, token, topicHash, driverHash, exit, {}};
    ring.writePosition.store(writePosition + EVENTS_PER_SPAN, std::memory_order_release);
}

} // namespace

void InitializeFromEnvironment() noexcept
{
    runtime_mode.store(ParseMode(std::getenv("IBMW_COMM_TRACE")), std::memory_order_release);
}

RuntimeMode Mode() noexcept
{
    return runtime_mode.load(std::memory_order_relaxed);
}

void SetModeForTest(RuntimeMode value) noexcept
{
    runtime_mode.store(value, std::memory_order_release);
}

void SetClockForTest(ClockForTest clock) noexcept
{
    clock_source.store(clock ? clock : &SteadyClockNanoseconds, std::memory_order_release);
}

transport::internal::PublishEnvelopeV1 CapturePublishEnvelope() noexcept
{
    if (Mode() == RuntimeMode::off) {
        return transport::internal::InvalidPublishEnvelopeV1();
    }
    return transport::internal::PublishEnvelopeV1{
        transport::internal::kPublishEnvelopeAbiV1,     sizeof(transport::internal::PublishEnvelopeV1),
        transport::internal::kPublishEnvelopeValid,     transport::internal::kPublishPathSendAccess,
        clock_source.load(std::memory_order_relaxed)(), 0};
}

void Emit(EventKind kind, uint64_t token, uint32_t topicHash, uint16_t driverHash) noexcept
{
    const RuntimeMode currentMode = Mode();
    if (!ShouldRecord(currentMode, token)) {
        return;
    }
    ThreadState& state = LocalState();
    const size_t ringIndex = AcquireRing(state);
    if (ringIndex >= kMaxThreadRings) {
        RecordDrop(state, nullptr);
        return;
    }
    const bool publish = kind == EventKind::publish_enter || kind == EventKind::publish_return;
    EnqueueSpan(ringIndex, publish ? EventKind::publish_enter : EventKind::callback_enter,
                publish ? EventKind::publish_return : EventKind::callback_exit,
                clock_source.load(std::memory_order_relaxed)(), token, topicHash, driverHash);
}

size_t Drain(Event* output, size_t outputCapacity) noexcept
{
    if (output == nullptr || outputCapacity < EVENTS_PER_SPAN) {
        return 0;
    }
    TryGuard guard;
    if (!guard) {
        return 0;
    }
    size_t count = 0;
    for (ThreadRing& ring : rings) {
        if (outputCapacity - count < EVENTS_PER_SPAN) {
            break;
        }
        const SlotState state = ring.state.load(std::memory_order_acquire);
        if (state != SlotState::ACTIVE && state != SlotState::RETIRED) {
            continue;
        }
        uint64_t readPosition = ring.readPosition.load(std::memory_order_relaxed);
        const uint64_t writePosition = ring.writePosition.load(std::memory_order_acquire);
        while (outputCapacity - count >= EVENTS_PER_SPAN && writePosition - readPosition >= EVENTS_PER_SPAN) {
            const Event& enter = ring.events[readPosition % kCapacity];
            const Event& exit = ring.events[(readPosition + 1) % kCapacity];
            const bool validPair = enter.token == exit.token && enter.topic_hash == exit.topic_hash &&
                                   enter.driver_hash == exit.driver_hash && IsValidPair(enter.kind, exit.kind);
            if (!validPair) {
                break;
            }
            output[count++] = enter;
            output[count++] = exit;
            readPosition += EVENTS_PER_SPAN;
        }
        ring.readPosition.store(readPosition, std::memory_order_release);
        if (state == SlotState::RETIRED && readPosition == writePosition) {
            ring.state.store(SlotState::FREE, std::memory_order_release);
        }
    }
    return count;
}

size_t Pending() noexcept
{
    BlockingGuard guard;
    size_t total = 0;
    for (const ThreadRing& ring : rings) {
        const SlotState state = ring.state.load(std::memory_order_acquire);
        if (state != SlotState::ACTIVE && state != SlotState::RETIRED) {
            continue;
        }
        const uint64_t readPosition = ring.readPosition.load(std::memory_order_acquire);
        const uint64_t writePosition = ring.writePosition.load(std::memory_order_acquire);
        if (writePosition >= readPosition) {
            const uint64_t count = writePosition - readPosition;
            total += static_cast<size_t>(count > kCapacity ? kCapacity : count);
        }
    }
    return total;
}

uint64_t Dropped() noexcept
{
    return total_drop_count.load(std::memory_order_relaxed);
}

uint64_t CurrentThreadDropped() noexcept
{
    ThreadState& state = LocalState();
    if (state.ringIndex < kMaxThreadRings) {
        return rings[state.ringIndex].dropCount.load(std::memory_order_relaxed);
    }
    return state.unregisteredDropCount;
}

uint64_t RegistryDropped() noexcept
{
    return registry_drop_count.load(std::memory_order_relaxed);
}

size_t RegisteredThreads() noexcept
{
    BlockingGuard guard;
    size_t count = 0;
    for (const ThreadRing& ring : rings) {
        const SlotState state = ring.state.load(std::memory_order_acquire);
        if (state == SlotState::ACTIVE || state == SlotState::RETIRED) {
            ++count;
        }
    }
    return count;
}

size_t SnapshotThreadDrops(uint64_t* output, size_t outputCapacity) noexcept
{
    if (output == nullptr) {
        return 0;
    }
    BlockingGuard guard;
    size_t count = 0;
    for (const ThreadRing& ring : rings) {
        if (count == outputCapacity) {
            break;
        }
        const SlotState state = ring.state.load(std::memory_order_acquire);
        if (state != SlotState::ACTIVE && state != SlotState::RETIRED) {
            continue;
        }
        output[count++] = ring.dropCount.load(std::memory_order_relaxed);
    }
    return count;
}

void ResetForTest() noexcept
{
    BlockingGuard guard;
    total_drop_count.store(0, std::memory_order_relaxed);
    registry_drop_count.store(0, std::memory_order_relaxed);
    runtime_mode.store(RuntimeMode::off, std::memory_order_relaxed);
    clock_source.store(&SteadyClockNanoseconds, std::memory_order_relaxed);
    for (ThreadRing& ring : rings) {
        ring.readPosition.store(0, std::memory_order_relaxed);
        ring.writePosition.store(0, std::memory_order_relaxed);
        ring.dropCount.store(0, std::memory_order_relaxed);
        ring.generation.fetch_add(1, std::memory_order_relaxed);
        ring.state.store(SlotState::FREE, std::memory_order_relaxed);
    }
    registry_epoch.fetch_add(1, std::memory_order_release);
}

uint64_t CurrentCallbackRegistrationId() noexcept
{
    return current_callback_registration_id;
}

CallbackScope::CallbackScope(uint64_t callbackRegistrationId) noexcept
    : previous_callback_registration_id_(current_callback_registration_id)
{
    current_callback_registration_id = callbackRegistrationId;
}

CallbackScope::~CallbackScope() noexcept
{
    current_callback_registration_id = previous_callback_registration_id_;
}

Scope::Scope(EventKind enter, EventKind exit, uint64_t token, uint32_t topicHash, uint16_t driverHash) noexcept
    : enter_(enter),
      exit_(exit),
      token_(token),
      start_timestamp_ns_(0),
      topic_hash_(topicHash),
      driver_hash_(driverHash),
      ring_index_(INVALID_RING),
      active_(false)
{
    const RuntimeMode currentMode = Mode();
    if (!ShouldRecord(currentMode, token)) {
        return;
    }
    ThreadState& state = LocalState();
    ring_index_ = AcquireRing(state);
    if (ring_index_ >= kMaxThreadRings) {
        RecordDrop(state, nullptr);
        return;
    }
    start_timestamp_ns_ = clock_source.load(std::memory_order_relaxed)();
    active_ = true;
}

Scope::~Scope() noexcept
{
    if (active_) {
        EnqueueSpan(ring_index_, enter_, exit_, start_timestamp_ns_, token_, topic_hash_, driver_hash_);
    }
}

} // namespace ibmw::runtime::core::observability::comm_trace
