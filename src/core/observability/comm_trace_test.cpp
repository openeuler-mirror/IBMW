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

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace ibmw::runtime::core::observability::comm_trace {
namespace {

// Each span is recorded as an enter event followed by its exit event.
constexpr size_t EVENTS_PER_SPAN = 2;
constexpr uint64_t CLOCK_START_NS = 1000;
constexpr uint64_t SCOPE_TOKEN = 42;
constexpr uint32_t SCOPE_TOPIC_HASH = 7;
constexpr uint16_t SCOPE_DRIVER_HASH = 3;
constexpr uint64_t OUTER_CALLBACK_ID = 17;
constexpr uint64_t INNER_CALLBACK_ID = 29;
constexpr uint64_t CALLBACK_REGISTRATION_ID = 73;
// Token of the span emitted after the ring is full.
constexpr uint64_t OVERFLOW_TOKEN = 9999;
constexpr uint64_t SAMPLED_TOKEN_COUNT = 32;
constexpr size_t ZERO_TOKEN_COUNT = 8;
constexpr size_t SAMPLED_EVENTS_CAPACITY = (SAMPLED_TOKEN_COUNT + ZERO_TOKEN_COUNT) * EVENTS_PER_SPAN;
constexpr size_t FIRST_THREAD_OVERFLOW_SPANS = 3;
constexpr uint64_t FIRST_THREAD_TOKEN_BASE = 1000;
constexpr size_t SECOND_THREAD_SPANS = 4;
constexpr uint64_t SECOND_THREAD_TOKEN_BASE = 2000;
constexpr size_t SECOND_THREAD_EVENTS = SECOND_THREAD_SPANS * EVENTS_PER_SPAN;
// Tokens of the single spans of the drain, invalid span and retired ring tests.
constexpr uint64_t DRAIN_SPAN_TOKEN = 7;
constexpr uint64_t INVALID_SPAN_TOKEN = 8;
constexpr uint64_t RETIRED_RING_SPAN_TOKEN = 9;

std::atomic<uint64_t> clock_calls{0};

uint64_t CountingClock() noexcept
{
    return CLOCK_START_NS + clock_calls.fetch_add(1, std::memory_order_relaxed);
}

class CommTraceTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        reset_for_test();
        clock_calls.store(0, std::memory_order_relaxed);
        SetClockForTest(&CountingClock);
    }
};

TEST_F(CommTraceTest, OffEmitsNothingAndDoesNotReadClock)
{
    SetModeForTest(RuntimeMode::off);
    Emit(EventKind::publish_enter);
    {
        Scope scope(EventKind::callback_enter, EventKind::callback_exit);
    }

    Event event{};
    EXPECT_EQ(drain(&event, 1), 0U);
    EXPECT_EQ(clock_calls.load(std::memory_order_relaxed), 0U);
}

TEST_F(CommTraceTest, OffCaptureReturnsInvalidWithoutReadingClock)
{
    SetModeForTest(RuntimeMode::off);
    const auto envelope = CapturePublishEnvelope();
    EXPECT_FALSE(envelope.valid());
    EXPECT_EQ(clock_calls.load(std::memory_order_relaxed), 0U);
}

TEST_F(CommTraceTest, FullAndSampledCaptureImmediately)
{
    SetModeForTest(RuntimeMode::full);
    const auto full = CapturePublishEnvelope();
    ASSERT_TRUE(full.valid());
    EXPECT_EQ(full.publish_enter_ns, CLOCK_START_NS);

    SetModeForTest(RuntimeMode::sampled);
    const auto sampled = CapturePublishEnvelope();
    ASSERT_TRUE(sampled.valid());
    EXPECT_EQ(sampled.publish_enter_ns, CLOCK_START_NS + 1);
    EXPECT_EQ(clock_calls.load(std::memory_order_relaxed), 2U);
}

TEST_F(CommTraceTest, FullScopeDrainsEnterAndExit)
{
    SetModeForTest(RuntimeMode::full);
    {
        Scope scope(EventKind::publish_enter, EventKind::publish_return, SCOPE_TOKEN, SCOPE_TOPIC_HASH,
                    SCOPE_DRIVER_HASH);
    }

    Event events[EVENTS_PER_SPAN]{};
    ASSERT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    EXPECT_EQ(events[0].kind, EventKind::publish_enter);
    EXPECT_EQ(events[1].kind, EventKind::publish_return);
    EXPECT_EQ(events[0].token, SCOPE_TOKEN);
    EXPECT_EQ(events[0].timestamp_ns, CLOCK_START_NS);
    EXPECT_EQ(events[1].timestamp_ns, CLOCK_START_NS + 1);
}

TEST_F(CommTraceTest, CallbackRegistrationScopeRestoresNestedIdentity)
{
    EXPECT_EQ(CurrentCallbackRegistrationId(), 0U);
    {
        CallbackScope outer(OUTER_CALLBACK_ID);
        EXPECT_EQ(CurrentCallbackRegistrationId(), OUTER_CALLBACK_ID);
        {
            CallbackScope inner(INNER_CALLBACK_ID);
            EXPECT_EQ(CurrentCallbackRegistrationId(), INNER_CALLBACK_ID);
        }
        EXPECT_EQ(CurrentCallbackRegistrationId(), OUTER_CALLBACK_ID);
    }
    EXPECT_EQ(CurrentCallbackRegistrationId(), 0U);
}

TEST_F(CommTraceTest, CallbackEventUsesCurrentRegistrationIdentity)
{
    SetModeForTest(RuntimeMode::full);
    {
        CallbackScope callbackRegistration(CALLBACK_REGISTRATION_ID);
        IBMW_COMM_TRACE_CALLBACK_SCOPE();
    }

    Event events[EVENTS_PER_SPAN]{};
    ASSERT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    EXPECT_EQ(events[0].kind, EventKind::callback_enter);
    EXPECT_EQ(events[1].kind, EventKind::callback_exit);
    EXPECT_EQ(events[0].token, CALLBACK_REGISTRATION_ID);
    EXPECT_EQ(events[1].token, CALLBACK_REGISTRATION_ID);
}

TEST_F(CommTraceTest, FullBufferDropsNewEventsWithoutOverwrite)
{
    SetModeForTest(RuntimeMode::full);
    for (uint64_t token = 1; token <= kCapacity / EVENTS_PER_SPAN; ++token) {
        Emit(EventKind::publish_enter, token);
    }
    Emit(EventKind::publish_enter, OVERFLOW_TOKEN);

    std::vector<Event> events(kCapacity);
    ASSERT_EQ(drain(events.data(), events.size()), kCapacity);
    EXPECT_EQ(dropped(), 1U);
    for (size_t i = 0; i < events.size(); i += EVENTS_PER_SPAN) {
        EXPECT_EQ(events[i].token, i / EVENTS_PER_SPAN + 1);
        EXPECT_EQ(events[i].token, events[i + 1].token);
    }
}

TEST_F(CommTraceTest, FullBufferDropsWholeSpanWithoutOrphan)
{
    SetModeForTest(RuntimeMode::full);
    for (uint64_t token = 1; token <= kCapacity / EVENTS_PER_SPAN; ++token) {
        Scope scope(EventKind::publish_enter, EventKind::publish_return, token);
    }
    {
        Scope scope(EventKind::publish_enter, EventKind::publish_return, OVERFLOW_TOKEN);
    }

    std::vector<Event> events(kCapacity);
    ASSERT_EQ(drain(events.data(), events.size()), kCapacity);
    EXPECT_EQ(dropped(), 1U);
    for (size_t i = 0; i < events.size(); i += EVENTS_PER_SPAN) {
        EXPECT_EQ(events[i].kind, EventKind::publish_enter);
        EXPECT_EQ(events[i + 1].kind, EventKind::publish_return);
        EXPECT_EQ(events[i].token, events[i + 1].token);
    }
}

TEST_F(CommTraceTest, SampledModeIsDeterministicAndZeroTokenIsEligible)
{
    SetModeForTest(RuntimeMode::sampled);
    for (uint64_t token = 1; token <= SAMPLED_TOKEN_COUNT; ++token) {
        Emit(EventKind::publish_enter, token);
    }
    for (size_t i = 0; i < ZERO_TOKEN_COUNT; ++i) {
        Emit(EventKind::publish_enter, 0);
    }

    Event firstRun[SAMPLED_EVENTS_CAPACITY]{};
    const size_t firstCount = drain(firstRun, SAMPLED_EVENTS_CAPACITY);
    ASSERT_GT(firstCount, 0U);
    size_t sampledZeroTokens = 0;
    for (size_t i = 0; i < firstCount; i += EVENTS_PER_SPAN) {
        if (firstRun[i].token == 0) {
            ++sampledZeroTokens;
        }
    }
    EXPECT_GT(sampledZeroTokens, 0U);
    EXPECT_LT(sampledZeroTokens, ZERO_TOKEN_COUNT);

    reset_for_test();
    SetClockForTest(&CountingClock);
    SetModeForTest(RuntimeMode::sampled);
    for (uint64_t token = 1; token <= SAMPLED_TOKEN_COUNT; ++token) {
        Emit(EventKind::publish_enter, token);
    }
    for (size_t i = 0; i < ZERO_TOKEN_COUNT; ++i) {
        Emit(EventKind::publish_enter, 0);
    }
    Event secondRun[SAMPLED_EVENTS_CAPACITY]{};
    const size_t secondCount = drain(secondRun, SAMPLED_EVENTS_CAPACITY);
    ASSERT_EQ(secondCount, firstCount);
    for (size_t i = 0; i < firstCount; ++i) {
        EXPECT_EQ(secondRun[i].token, firstRun[i].token);
    }
}

TEST_F(CommTraceTest, PendingSnapshotIsBoundedDuringConcurrentDrain)
{
    SetModeForTest(RuntimeMode::full);
    constexpr size_t kThreads = 4;
    constexpr size_t kEventsPerThread = 32;
    constexpr size_t kTotalEvents = kThreads * kEventsPerThread * EVENTS_PER_SPAN;
    Event events[kTotalEvents]{};
    std::atomic_bool producersDone{false};
    size_t drained = 0;
    std::thread consumer([&producersDone, &drained, &events] {
        while (!producersDone.load(std::memory_order_acquire) || drained < kTotalEvents) {
            EXPECT_LE(pending(), kThreads * kCapacity);
            drained += drain(events + drained, kTotalEvents - drained);
            if (drained < kTotalEvents) {
                std::this_thread::yield();
            }
        }
    });

    std::vector<std::thread> threads;
    for (size_t thread = 0; thread < kThreads; ++thread) {
        threads.emplace_back([thread] {
            for (size_t i = 0; i < kEventsPerThread; ++i) {
                Emit(EventKind::callback_enter, thread * kEventsPerThread + i + 1);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    producersDone.store(true, std::memory_order_release);
    consumer.join();

    EXPECT_EQ(drained, kTotalEvents);
    EXPECT_EQ(dropped(), 0U);
}

TEST_F(CommTraceTest, ThreadCapacityAndDropAccountingAreIsolated)
{
    SetModeForTest(RuntimeMode::full);
    std::atomic<uint64_t> firstThreadDrops{0};
    std::atomic<uint64_t> secondThreadDrops{0};
    std::thread first([&firstThreadDrops] {
        for (size_t i = 0; i < kCapacity / EVENTS_PER_SPAN + FIRST_THREAD_OVERFLOW_SPANS; ++i) {
            Emit(EventKind::callback_enter, FIRST_THREAD_TOKEN_BASE + i);
        }
        firstThreadDrops.store(current_thread_dropped(), std::memory_order_release);
    });
    std::thread second([&secondThreadDrops] {
        for (size_t i = 0; i < SECOND_THREAD_SPANS; ++i) {
            Emit(EventKind::callback_enter, SECOND_THREAD_TOKEN_BASE + i);
        }
        secondThreadDrops.store(current_thread_dropped(), std::memory_order_release);
    });
    first.join();
    second.join();

    std::vector<Event> events(kCapacity + SECOND_THREAD_EVENTS);
    ASSERT_EQ(drain(events.data(), events.size()), kCapacity + SECOND_THREAD_EVENTS);
    EXPECT_EQ(firstThreadDrops.load(std::memory_order_acquire), FIRST_THREAD_OVERFLOW_SPANS);
    EXPECT_EQ(secondThreadDrops.load(std::memory_order_acquire), 0U);
    EXPECT_EQ(dropped(), FIRST_THREAD_OVERFLOW_SPANS);
    EXPECT_EQ(registry_dropped(), 0U);
    EXPECT_EQ(registered_threads(), 0U);
    size_t secondThreadEvents = 0;
    for (const Event& event : events) {
        if (event.token >= SECOND_THREAD_TOKEN_BASE && event.token < SECOND_THREAD_TOKEN_BASE + SECOND_THREAD_SPANS) {
            ++secondThreadEvents;
        }
    }
    EXPECT_EQ(secondThreadEvents, SECOND_THREAD_EVENTS);
}

TEST_F(CommTraceTest, RegistryLimitDropsWithoutDanglingThreadState)
{
    SetModeForTest(RuntimeMode::full);
    for (size_t i = 0; i < kMaxThreadRings + 1; ++i) {
        std::thread producer([i] { Emit(EventKind::callback_enter, i + 1); });
        producer.join();
    }

    EXPECT_EQ(registered_threads(), kMaxThreadRings);
    EXPECT_EQ(pending(), kMaxThreadRings * EVENTS_PER_SPAN);
    EXPECT_EQ(registry_dropped(), 1U);
    EXPECT_EQ(dropped(), 1U);
}

void ReturnThroughScope()
{
    IBMW_COMM_TRACE_SCOPE(publish_enter, publish_return);
    return;
}

TEST_F(CommTraceTest, ScopePairsAnEarlyReturn)
{
    SetModeForTest(RuntimeMode::full);
    ReturnThroughScope();
    Event events[EVENTS_PER_SPAN]{};
    ASSERT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    EXPECT_EQ(events[0].kind, EventKind::publish_enter);
    EXPECT_EQ(events[1].kind, EventKind::publish_return);
}

TEST_F(CommTraceTest, DrainCapacityOneNeverSplitsSpan)
{
    SetModeForTest(RuntimeMode::full);
    {
        Scope scope(EventKind::publish_enter, EventKind::publish_return, DRAIN_SPAN_TOKEN);
    }
    Event events[EVENTS_PER_SPAN]{};
    EXPECT_EQ(drain(events, 1), 0U);
    EXPECT_EQ(pending(), EVENTS_PER_SPAN);
    EXPECT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    EXPECT_EQ(events[0].token, events[1].token);
}

TEST_F(CommTraceTest, InvalidSpanKindsAreDroppedBeforeEnteringRing)
{
    SetModeForTest(RuntimeMode::full);
    {
        Scope scope(EventKind::publish_enter, EventKind::callback_exit, INVALID_SPAN_TOKEN);
    }
    Event events[EVENTS_PER_SPAN]{};
    EXPECT_EQ(drain(events, EVENTS_PER_SPAN), 0U);
    EXPECT_EQ(pending(), 0U);
    EXPECT_EQ(dropped(), 1U);
}

TEST_F(CommTraceTest, EmptyThreadRingIsReleasedAtThreadExit)
{
    SetModeForTest(RuntimeMode::full);
    std::thread producer([] {
        {
            Scope scope(EventKind::callback_enter, EventKind::callback_exit, 1);
        }
        Event events[EVENTS_PER_SPAN]{};
        EXPECT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    });
    producer.join();
    EXPECT_EQ(registered_threads(), 0U);
}

TEST_F(CommTraceTest, RetiredRingIsReleasedAfterDrain)
{
    SetModeForTest(RuntimeMode::full);
    std::thread([] {
        Scope scope(EventKind::callback_enter, EventKind::callback_exit, RETIRED_RING_SPAN_TOKEN);
    }).join();
    EXPECT_EQ(registered_threads(), 1U);
    EXPECT_EQ(pending(), EVENTS_PER_SPAN);
    Event events[EVENTS_PER_SPAN]{};
    ASSERT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    EXPECT_EQ(registered_threads(), 0U);
}

TEST_F(CommTraceTest, ConcurrentDrainsNeverDuplicateSpans)
{
    SetModeForTest(RuntimeMode::full);
    constexpr size_t kSpans = 64;
    for (size_t i = 0; i < kSpans; ++i) {
        Scope scope(EventKind::publish_enter, EventKind::publish_return, i + 1);
    }
    Event first[kCapacity]{};
    Event second[kCapacity]{};
    std::atomic_bool start{false};
    size_t firstCount = 0;
    size_t secondCount = 0;
    std::thread a([&start, &firstCount, &first] {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        firstCount = drain(first, kCapacity);
    });
    std::thread b([&start, &secondCount, &second] {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        secondCount = drain(second, kCapacity);
    });
    start.store(true, std::memory_order_release);
    a.join();
    b.join();
    EXPECT_EQ(firstCount + secondCount, kSpans * EVENTS_PER_SPAN);
    EXPECT_EQ(firstCount % EVENTS_PER_SPAN, 0U);
    EXPECT_EQ(secondCount % EVENTS_PER_SPAN, 0U);
    EXPECT_EQ(pending(), 0U);
}

TEST_F(CommTraceTest, ThreadChurnReusesSlotsBeyondRegistryCapacity)
{
    SetModeForTest(RuntimeMode::full);
    constexpr size_t kThreads = kMaxThreadRings * 4;
    for (size_t i = 0; i < kThreads; ++i) {
        std::thread([i] { Scope scope(EventKind::callback_enter, EventKind::callback_exit, i + 1); }).join();
        Event events[EVENTS_PER_SPAN]{};
        ASSERT_EQ(drain(events, EVENTS_PER_SPAN), EVENTS_PER_SPAN);
    }
    EXPECT_EQ(registry_dropped(), 0U);
    EXPECT_EQ(registered_threads(), 0U);
}

TEST_F(CommTraceTest, CapabilityIsExplicitlyStageOnly)
{
    static_assert(kStageOnly);
    EXPECT_TRUE(kStageOnly);
}

} // namespace
} // namespace ibmw::runtime::core::observability::comm_trace
