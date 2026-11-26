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

// Regression tests for the time manipulator executor:
// EXT-016: invalid dt / wheel sizes are rejected at initialization.
// EXT-018: time ratios are validated and rounded.
// EXT-017: virtual time is in the system clock domain, time points before
// the start are due at once, and tasks on every wheel level (and beyond)
// run at their tick.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#include "cpp/util/string.h"
#include "time_manipulator_ext/time_manipulator_executor.h"

namespace ibmw::extensions::time_manipulator_extension {
namespace {

using namespace std::chrono_literals;

// Runs every task on the calling thread.
class InlineExecutor {
public:
    executor::ExecutorHandle Handle() { return executor::ExecutorHandle(&base_); }

private:
    ibmw_executor_base_t base_{
        .type = [](void*) { return ibmw::util::ToIbmwStringView("inline"); },
        .name = [](void*) { return ibmw::util::ToIbmwStringView("inline"); },
        .is_thread_safe = [](void*) { return true; },
        .is_in_current_executor = [](void*) { return false; },
        .supports_timed_dispatch = [](void*) { return false; },
        .dispatch = [](void*, ibmw_function_base_t* task) { executor::Task{task}(); },
        .now = [](void*) -> uint64_t { return 0; },
        .dispatch_at_ns = [](void*, uint64_t, ibmw_function_base_t* task) { executor::Task{task}(); },
        .ctx = nullptr};
};

class TimeManipulatorExecutorTest : public ::testing::Test {
protected:
    void Init(const std::string& options)
    {
        executor_.RegisterGetExecutorFunc([this](std::string_view) { return inline_.Handle(); });
        executor_.Initialize("tm", YAML::Load(options));
    }

    void TearDown() override { executor_.Shutdown(); }

    InlineExecutor inline_;
    TimeManipulatorExecutor executor_;
};

TEST(TimeManipulatorExecutorInit, RejectsInvalidDtAndWheelSizes)
{
    for (const char* options : {"{bind_executor: x, dt_us: 0}", "{bind_executor: x, wheel_size: []}",
                                "{bind_executor: x, wheel_size: [4, 1]}", "{bind_executor: x, wheel_size: [0]}"}) {
        InlineExecutor inlineExecutor;
        TimeManipulatorExecutor executor;
        executor.RegisterGetExecutorFunc([&inlineExecutor](std::string_view) { return inlineExecutor.Handle(); });
        EXPECT_ANY_THROW(executor.Initialize("tm", YAML::Load(options))) << options;
    }
}

// EXT-018: NaN, infinity and ratios above max_ratio are rejected (casting
// them to uint32_t is undefined behavior); ratios round to the nearest step.
TEST(TimeManipulatorExecutorInit, RejectsInvalidRatios)
{
    for (const char* options : {"{bind_executor: x, init_ratio: .nan}", "{bind_executor: x, init_ratio: .inf}",
                                "{bind_executor: x, init_ratio: 1e12}", "{bind_executor: x, init_ratio: 1001}",
                                "{bind_executor: x, max_ratio: 0.5}", "{bind_executor: x, max_ratio: .inf}"}) {
        InlineExecutor inlineExecutor;
        TimeManipulatorExecutor executor;
        executor.RegisterGetExecutorFunc([&inlineExecutor](std::string_view) { return inlineExecutor.Handle(); });
        EXPECT_ANY_THROW(executor.Initialize("tm", YAML::Load(options))) << options;
    }
}

TEST_F(TimeManipulatorExecutorTest, SetTimeRatioValidatesAndRounds)
{
    Init("{bind_executor: x, init_ratio: 4}");
    EXPECT_DOUBLE_EQ(executor_.GetTimeRatio(), 4.0);
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                       -std::numeric_limits<double>::infinity(), 1e12, 1000.5, 5e9}) {
        EXPECT_FALSE(executor_.SetTimeRatio(bad)) << bad;
        EXPECT_DOUBLE_EQ(executor_.GetTimeRatio(), 4.0) << bad;
    }
    const std::pair<double, double> cases[] = {{1000.0, 1000.0}, {1.9, 2.0}, {1.4, 1.0},  {1.0, 1.0},  {0.3, 1.0 / 3},
                                               {0.25, 0.25},     {0.0, 0.0}, {-1.0, 0.0}, {1e-20, 0.0}};
    for (auto [ratio, applied] : cases) {
        EXPECT_TRUE(executor_.SetTimeRatio(ratio)) << ratio;
        EXPECT_DOUBLE_EQ(executor_.GetTimeRatio(), applied) << ratio;
    }
}

// EXT-019: a paused timer reacts at once instead of within its next second.
TEST_F(TimeManipulatorExecutorTest, PauseEndsAtOnceOnResumeAndShutdown)
{
    Init("{bind_executor: x, dt_us: 1000}");
    executor_.Start();
    ASSERT_TRUE(executor_.SetTimeRatio(0.0));
    std::this_thread::sleep_for(100ms); // the timer thread is paused by now

    const auto pausedNow = executor_.Now();
    auto begin = std::chrono::steady_clock::now();
    ASSERT_TRUE(executor_.SetTimeRatio(1.0));
    while (executor_.Now() == pausedNow && std::chrono::steady_clock::now() - begin < 2s) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 500ms);

    ASSERT_TRUE(executor_.SetTimeRatio(0.0));
    std::this_thread::sleep_for(100ms);
    begin = std::chrono::steady_clock::now();
    executor_.Shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 500ms);
}

// A slowed tick sleeps in pieces of up to 1 s. Tasks of the tick it was sleeping
// for are not due and do not run.
TEST(TimeManipulatorExecutorSlowTick, ShutdownEndsItWithoutRunningItsTasks)
{
    for (const char* useSystemClock : {"false", "true"}) {
        InlineExecutor inlineExecutor;
        TimeManipulatorExecutor executor;
        executor.RegisterGetExecutorFunc([&inlineExecutor](std::string_view) { return inlineExecutor.Handle(); });
        executor.Initialize("tm", YAML::Load(std::string("{bind_executor: x, dt_us: 1000, "
                                                         "use_system_clock: ") +
                                             useSystemClock + "}"));
        executor.Start();
        EXPECT_TRUE(executor.SetTimeRatio(0.0001)); // 10 s a tick, from the next tick on
        // The last 1 ms tick is over once Now() stays put: the long sleep has begun.
        auto seen = executor.Now();
        auto seenAt = std::chrono::steady_clock::now();
        const auto limit = seenAt + 5s;
        while (std::chrono::steady_clock::now() - seenAt < 100ms && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(1ms);
            if (const auto now = executor.Now(); now != seen) {
                seen = now;
                seenAt = std::chrono::steady_clock::now();
            }
        }
        std::atomic_bool ran = false;
        executor.DispatchAt(executor.Now(), [&ran] { ran = true; }); // in the tick being slept for
        const auto begin = std::chrono::steady_clock::now();
        executor.Shutdown();
        EXPECT_LT(std::chrono::steady_clock::now() - begin, 500ms);
        EXPECT_FALSE(ran.load());
    }
}

// Waking the slow tick's sleep for anything but shutdown does not shorten it.
// The + 2 allows for the old ratio's tick in flight and a lagging timer thread.
TEST_F(TimeManipulatorExecutorTest, RatioChangeDoesNotShortenASlowTick)
{
    Init("{bind_executor: x, dt_us: 20000}");
    executor_.Start();
    ASSERT_TRUE(executor_.SetTimeRatio(0.02)); // 1 s a tick, from the next tick on
    const auto startNow = executor_.Now();
    const auto begin = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - begin < 600ms) {
        ASSERT_TRUE(executor_.SetTimeRatio(0.02));
        std::this_thread::sleep_for(1ms);
    }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    const auto ticks = (executor_.Now() - startNow) / 20ms;
    EXPECT_LE(ticks, elapsed / 1s + 2);
}

TEST_F(TimeManipulatorExecutorTest, NowIsInTheSystemClockDomain)
{
    Init("{bind_executor: x, dt_us: 1000, use_system_clock: false}");
    executor_.Start();
    const auto diff = executor_.Now() - std::chrono::system_clock::now();
    EXPECT_LT(std::chrono::abs(diff), 1s);
}

TEST_F(TimeManipulatorExecutorTest, TimePointBeforeStartRunsAtOnce)
{
    Init("{bind_executor: x, dt_us: 1000}");
    executor_.Start();
    bool ran = false;
    executor_.DispatchAt(std::chrono::system_clock::time_point(1s), [&ran] { ran = true; });
    EXPECT_TRUE(ran);
}

TEST_F(TimeManipulatorExecutorTest, DispatchAfterShutdownIsDropped)
{
    Init("{bind_executor: x, dt_us: 1000}");
    executor_.Start();
    executor_.Shutdown();
    bool ran = false;
    executor_.DispatchAt(executor_.Now() + 1h, [&ran] { ran = true; });
    EXPECT_FALSE(ran);
}

// Wheels of 4 and 4 ticks: targets land on level 0, level 1 and the
// overflow map. Every task must run at its own tick: Now() while it runs is
// the end of that tick (the tick is advanced before its tasks run).
TEST_F(TimeManipulatorExecutorTest, TasksOnEveryLevelRunAtTheirTick)
{
    Init("{bind_executor: x, dt_us: 1000, wheel_size: [4, 4], init_ratio: 0}");
    executor_.Start(); // paused: the schedule is built against a fixed Now()

    const std::vector<int> offsetsMs = {1, 3, 4, 5, 7, 9, 15, 16, 17, 21, 31, 33, 47, 64, 70, 150};
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::pair<int, std::chrono::nanoseconds>> runs; // (offset, run time - target)
    const auto base = executor_.Now();
    for (int offset : offsetsMs) {
        const auto target = base + std::chrono::milliseconds(offset);
        executor_.DispatchAt(target, [this, &mutex, &runs, &cv, offset, target] {
            std::lock_guard lock(mutex);
            runs.emplace_back(offset, executor_.Now() - target);
            cv.notify_all();
        });
    }
    executor_.SetTimeRatio(4.0);

    std::unique_lock lock(mutex);
    const bool allRan = cv.wait_for(lock, 10s, [&runs, &offsetsMs] { return runs.size() == offsetsMs.size(); });
    lock.unlock();
    executor_.Shutdown(); // no task may touch the locals after the test body
    ASSERT_TRUE(allRan) << "only " << runs.size() << " of " << offsetsMs.size() << " tasks ran";
    for (size_t i = 0; i < runs.size(); ++i) {
        EXPECT_EQ(runs[i].first, offsetsMs[i]) << "out of order at " << i;
        EXPECT_EQ(runs[i].second, 1ms) << "offset " << runs[i].first << " ms ran at the wrong tick";
    }
}

// Records whether tasks dispatched by DispatchTargets() run at their tick.
struct TickCheck {
    std::mutex mutex;
    std::condition_variable cv;
    int done = 0;
    std::vector<std::chrono::nanoseconds> wrong; // lateness of tasks not run at their tick
};

// Runs on the timer thread, where time stands still: dispatches one task per
// millisecond from now on.
void DispatchTargets(TimeManipulatorExecutor& executor, TickCheck& check, int targets)
{
    const auto now = executor.Now();
    for (int k = 0; k < targets; ++k) {
        const auto target = now + std::chrono::milliseconds(k);
        executor.DispatchAt(target, [&executor, &check, target] {
            std::lock_guard lock(check.mutex);
            if (executor.Now() - target != 1ms) {
                check.wrong.push_back(executor.Now() - target);
            }
            ++check.done;
            check.cv.notify_all();
        });
    }
}

// Tasks dispatched from tasks running at every tick, so that DispatchAt()
// also runs right before the higher levels and the far map are pulled down
// (the levels below about to wrap): every target must run at its own tick.
TEST(TimeManipulatorExecutorPlacement, TasksDispatchedAtAnyTickRunAtTheirTick)
{
    for (const char* wheel : {"[4, 4]", "[2, 3, 2]"}) {
        InlineExecutor inlineExecutor;
        TimeManipulatorExecutor executor;
        executor.RegisterGetExecutorFunc([&inlineExecutor](std::string_view) { return inlineExecutor.Handle(); });
        executor.Initialize(
            "tm", YAML::Load(std::string("{bind_executor: x, dt_us: 1000, init_ratio: 0, wheel_size: ") + wheel + "}"));
        executor.Start();

        constexpr int kDispatchers = 30;
        constexpr int kTargets = 30;
        TickCheck check;
        const auto base = executor.Now();
        for (int d = 0; d < kDispatchers; ++d) {
            executor.DispatchAt(base + std::chrono::milliseconds(d),
                                [&executor, &check] { DispatchTargets(executor, check, kTargets); });
        }
        executor.SetTimeRatio(1.0);

        std::unique_lock lock(check.mutex);
        const bool allRan = check.cv.wait_for(lock, 10s, [&check] { return check.done == kDispatchers * kTargets; });
        lock.unlock();
        executor.Shutdown(); // no task may touch the locals after this iteration
        ASSERT_TRUE(allRan) << wheel << ": only " << check.done << " of " << kDispatchers * kTargets << " tasks ran";
        if (!check.wrong.empty()) {
            const auto firstLateUs = std::chrono::duration_cast<std::chrono::microseconds>(check.wrong.front()).count();
            std::ostringstream why;
            why << wheel << ": " << check.wrong.size() << " tasks ran at the wrong tick, e.g. ";
            why << firstLateUs << " us after the target";
            ADD_FAILURE() << why.str();
        }
    }
}

TEST(TimeManipulatorExecutorPlacement, DispatchBeforeStartIsDropped)
{
    InlineExecutor inlineExecutor;
    TimeManipulatorExecutor executor;
    executor.RegisterGetExecutorFunc([&inlineExecutor](std::string_view) { return inlineExecutor.Handle(); });
    executor.Initialize("tm", YAML::Load("{bind_executor: x, dt_us: 1000}"));
    bool ran = false;
    executor.DispatchAt(std::chrono::system_clock::now(), [&ran] { ran = true; });
    executor.Start();
    executor.Shutdown();
    EXPECT_FALSE(ran);
}

} // namespace
} // namespace ibmw::extensions::time_manipulator_extension
