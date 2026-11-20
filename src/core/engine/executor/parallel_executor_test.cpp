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

// ParallelExecutor integration tests. They run against whichever queue
// backend is configured (selfdev BoundedBlockingQueue or tbb).

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/executor/parallel_executor.h"

namespace ibmw::runtime::core::executor {
namespace {

using namespace std::chrono_literals;

// Waits until pred() holds or the deadline passes; returns pred().
template <typename Pred>
bool WaitFor(Pred pred, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

TEST(ParallelExecutorTest, DispatchAfterShutdownDoesNotRunTask)
{
    ParallelExecutor exe;
    exe.Initialize("parallel_after_shutdown", YAML::Load("{thread_num: 2}"));
    exe.Start();

    constexpr int kTasks = 200;
    std::atomic_int executed = 0;
    for (int ii = 0; ii < kTasks; ++ii) {
        exe.Dispatch([&executed]() { ++executed; });
    }
    ASSERT_TRUE(WaitFor([&executed]() { return executed.load() == kTasks; }, 5000ms));
    ASSERT_TRUE(WaitFor([&exe]() { return exe.CurrentTaskNum() == 0; }, 5000ms));

    exe.Shutdown();
    EXPECT_EQ(exe.GetState(), ParallelExecutor::State::kShutdown);

    // The rejected task is dropped (its captures released), never run.
    auto token = std::make_shared<int>(7);
    std::atomic_bool ran = false;
    exe.Dispatch([token, &ran]() { ran = true; });
    EXPECT_FALSE(ran.load());
    EXPECT_EQ(token.use_count(), 1);
    EXPECT_EQ(exe.CurrentTaskNum(), 0u);

    // Shutdown is idempotent.
    exe.Shutdown();
    EXPECT_EQ(exe.CurrentTaskNum(), 0u);
    EXPECT_EQ(executed.load(), kTasks);
}

TEST(ParallelExecutorTest, DispatchRacingShutdownNeitherCrashesNorHangs)
{
    for (int round = 0; round < 5; ++round) {
        ParallelExecutor exe;
        exe.Initialize("parallel_race_shutdown", YAML::Load("{thread_num: 4, queue_threshold: 1000000}"));
        exe.Start();

        constexpr int kProducers = 4;
        constexpr int kExtraAfterShutdown = 5;
        std::atomic_int64_t attempted = 0;
        std::atomic_int64_t executed = 0;
        std::vector<std::thread> producers;
        for (int ii = 0; ii < kProducers; ++ii) {
            producers.emplace_back([&exe, &attempted, &executed]() {
                while (exe.GetState() != ParallelExecutor::State::kShutdown) {
                    ++attempted;
                    exe.Dispatch([&executed]() { ++executed; });
                }
                // A few dispatches that are certainly after Shutdown started.
                for (int jj = 0; jj < kExtraAfterShutdown; ++jj) {
                    ++attempted;
                    exe.Dispatch([&executed]() { ++executed; });
                }
            });
        }

        std::this_thread::sleep_for(20ms);
        exe.Shutdown();
        for (auto& t : producers) {
            t.join();
        }

        const int64_t attemptedN = attempted.load();
        const int64_t executedN = executed.load();
        const int64_t pending = static_cast<int64_t>(exe.CurrentTaskNum());
        EXPECT_GT(executedN, 0);
        EXPECT_LE(executedN, attemptedN);
        // Tasks that slipped in during Shutdown may stay counted (tbb keeps them
        // queued), but the counter must never exceed what is really unexecuted.
        EXPECT_LE(pending, attemptedN - executedN) << "round " << round;

        // Nothing runs once the workers have been joined.
        std::this_thread::sleep_for(5ms);
        EXPECT_EQ(executed.load(), executedN);
    }
}

// Raises target to cur unless another thread already stored a larger value.
void RaiseToAtLeast(std::atomic_uint64_t& target, uint64_t cur)
{
    uint64_t prev = target.load();
    while (cur > prev && !target.compare_exchange_weak(prev, cur)) {
    }
}

// Dispatches count tasks that bump executed, yielding now and then so idle workers grab them at once.
void ProduceCountingTasks(ParallelExecutor& exe, std::atomic_uint64_t& executed, int producer, int count)
{
    for (int jj = 0; jj < count; ++jj) {
        exe.Dispatch([&executed]() { ++executed; });
        if ((jj + producer) % 8 == 0) {
            std::this_thread::yield();
        }
    }
}

// Regression test for the queue counter wrap: the counter used to be
// incremented after Emplace, so a worker could pop and decrement first,
// wrapping the uint32 counter to ~2^32 and making the threshold check reject
// tasks while the queue was nearly empty. Producers alternate bursts with
// yields so idle workers often grab a task right after it is inserted.
TEST(ParallelExecutorTest, ConcurrentDispatchCounterNeverWraps)
{
    constexpr int kRounds = 3;
    constexpr int kProducers = 8;
    constexpr int kPerProducer = 20000;
    constexpr uint64_t kTotal = static_cast<uint64_t>(kProducers) * kPerProducer;

    for (int round = 0; round < kRounds; ++round) {
        ParallelExecutor exe;
        exe.Initialize("parallel_counter", YAML::Load("{thread_num: 4, queue_threshold: " + std::to_string(2 * kTotal) +
                                                      ", threshold_alarm_interval_ms: 1000}"));
        exe.Start();

        std::atomic_uint64_t executed = 0;
        std::atomic_bool producing = true;
        std::atomic_uint64_t maxSeen = 0;

        std::thread sampler([&producing, &exe, &maxSeen]() {
            while (producing.load()) {
                RaiseToAtLeast(maxSeen, exe.CurrentTaskNum());
            }
        });

        std::vector<std::thread> producers;
        for (int ii = 0; ii < kProducers; ++ii) {
            producers.emplace_back([&exe, &executed, ii]() { ProduceCountingTasks(exe, executed, ii, kPerProducer); });
        }
        for (auto& t : producers) {
            t.join();
        }

        // Every task was accepted (the queue never reached the threshold) and runs.
        const bool allExecuted = WaitFor([&executed]() { return executed.load() == kTotal; }, 20000ms);
        EXPECT_TRUE(allExecuted) << "round " << round << ": executed " << executed.load() << " of " << kTotal;
        producing = false;
        sampler.join();

        EXPECT_LE(maxSeen.load(), kTotal) << "round " << round;
        EXPECT_LT(maxSeen.load(), uint64_t{1} << 31) << "round " << round;
        const bool drained = WaitFor([&exe]() { return exe.CurrentTaskNum() == 0; }, 5000ms);
        EXPECT_TRUE(drained) << "round " << round << ": CurrentTaskNum " << exe.CurrentTaskNum();

        exe.Shutdown();
        if (HasFailure()) {
            break;
        }
    }
}

TEST(ParallelExecutorTest, ThresholdRejectsOnlyAtLimit)
{
    ParallelExecutor exe;
    exe.Initialize("parallel_threshold",
                   YAML::Load("{thread_num: 1, queue_threshold: 10, threshold_alarm_interval_ms: 1000}"));
    exe.Start();

    // Block the only worker so queued tasks accumulate.
    std::atomic_bool release = false;
    std::atomic_bool blockerRunning = false;
    exe.Dispatch([&blockerRunning, &release]() {
        blockerRunning = true;
        while (!release.load()) {
            std::this_thread::sleep_for(1ms);
        }
    });
    ASSERT_TRUE(WaitFor([&blockerRunning]() { return blockerRunning.load(); }, 5000ms));

    std::atomic_int executed = 0;
    for (int ii = 0; ii < 20; ++ii) {
        exe.Dispatch([&executed]() { ++executed; });
    }
    // The blocker is still counted, so 9 more fit below the threshold of 10.
    EXPECT_EQ(exe.CurrentTaskNum(), 10u);

    release = true;
    EXPECT_TRUE(WaitFor([&exe]() { return exe.CurrentTaskNum() == 0; }, 5000ms));
    EXPECT_EQ(executed.load(), 9);

    exe.Shutdown();
}

} // namespace
} // namespace ibmw::runtime::core::executor
