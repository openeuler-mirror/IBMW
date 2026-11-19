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

// End-to-end executor benchmark comparing the selfdev backends with the
// third-party ones (oneTBB / libunifex) through the real IBMW executors:
//   1. ParallelExecutor Dispatch throughput, 4 workers, 1/4/8 producers.
//   2. co_await Schedule(exe) hops between two executors: ParallelExecutors
//      (queue + coroutine) and ThreadPoolExecutors (asio, identical in both
//      builds, so only the coroutine layer differs).
//   3. RpcClientTool Record + GetRecord throughput from 4 threads.
// Each metric prints one "RESULT <name> <value> <unit>" line.
// Built with -DIBMW_BUILD_SELFDEV_E2E_BENCH=ON; not registered with ctest.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "base/ibmw_config.h"
#include "cpp/co/ibmw_context.h"
#include "cpp/co/schedule.h"
#include "cpp/co/sync_wait.h"
#include "cpp/co/task.h"
#include "engine/executor/executor_access.h"
#include "engine/executor/parallel_executor.h"
#include "engine/executor/thread_pool_executor.h"
#include "engine/rpc_client_tool.h"

namespace ibmw::runtime::core::executor {
namespace {

using Clock = std::chrono::steady_clock;

double SecondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void Report(const std::string& name, double value, const char* unit)
{
    std::printf("RESULT %s %.4f %s\n", name.c_str(), value, unit);
    std::fflush(stdout);
}

void WaitUntil(const std::atomic_uint64_t& counter, uint64_t target)
{
    while (counter.load(std::memory_order_acquire) < target) {
        std::this_thread::yield();
    }
}

// Initialized and started executor plus its C ABI handle.
template <typename Executor>
class BenchExecutor {
public:
    BenchExecutor(std::string_view name, uint32_t threads) : access_(&executor_)
    {
        // threshold_alarm_interval_ms < 0 disables the ParallelExecutor queue
        // threshold check; ThreadPoolExecutor ignores the key.
        executor_.Initialize(
            name, YAML::Load("{thread_num: " + std::to_string(threads) + ", threshold_alarm_interval_ms: -1}"));
        executor_.Start();
    }
    ~BenchExecutor() { executor_.Shutdown(); }

    BenchExecutor(const BenchExecutor&) = delete;
    BenchExecutor& operator=(const BenchExecutor&) = delete;

    Executor& Get() { return executor_; }
    co::IbmwExecutor Co() const { return co::IbmwExecutor(ibmw::executor::ExecutorHandle(access_.NativeHandle())); }

private:
    Executor executor_;
    ExecutorAccess access_;
};

void BenchDispatch(uint32_t producers, uint64_t total)
{
    BenchExecutor<ParallelExecutor> exe("bench_parallel", 4);
    std::atomic_uint64_t executed = 0;
    const uint64_t perProducer = total / producers;
    const uint64_t expected = perProducer * producers;

    std::atomic_bool go = false;
    std::vector<std::thread> threads;
    for (uint32_t ii = 0; ii < producers; ++ii) {
        threads.emplace_back([&go, &perProducer, &exe, &executed]() {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (uint64_t jj = 0; jj < perProducer; ++jj) {
                exe.Get().Dispatch([&executed]() { executed.fetch_add(1, std::memory_order_release); });
            }
        });
    }
    const auto start = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto& t : threads) {
        t.join();
    }
    WaitUntil(executed, expected);
    const double sec = SecondsSince(start);
    Report("dispatch_p" + std::to_string(producers) + "_w4", expected / sec / 1e6, "Mtask/s");
}

co::Task<void> PingPong(co::IbmwExecutor a, co::IbmwExecutor b, uint64_t roundTrips)
{
    for (uint64_t ii = 0; ii < roundTrips; ++ii) {
        co_await co::Schedule(a);
        co_await co::Schedule(b);
    }
}

template <typename Executor>
void BenchCoHops(const char* exeTag, uint64_t roundTrips, uint32_t chains, uint32_t threadsPerExe)
{
    BenchExecutor<Executor> exeA("bench_co_a", threadsPerExe);
    BenchExecutor<Executor> exeB("bench_co_b", threadsPerExe);
    const uint64_t perChain = roundTrips / chains;

    std::atomic_bool go = false;
    std::vector<std::thread> waiters;
    for (uint32_t ii = 0; ii < chains; ++ii) {
        waiters.emplace_back([&go, &exeA, &exeB, &perChain]() {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            co::SyncWait(PingPong(exeA.Co(), exeB.Co(), perChain));
        });
    }
    const auto start = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto& t : waiters) {
        t.join();
    }
    const double sec = SecondsSince(start);
    const double hops = 2.0 * static_cast<double>(perChain * chains);

    const std::string tag =
        std::string("co_hop_") + exeTag + "_c" + std::to_string(chains) + "_t" + std::to_string(threadsPerExe);
    Report(tag + "_throughput", hops / sec / 1e6, "Mhop/s");
    if (chains == 1) {
        Report(tag + "_roundtrip_latency", sec / static_cast<double>(perChain) * 1e9, "ns");
    }
}

struct BenchRecorder {
    uint64_t seq = 0;
    uint64_t stamp = 0;
    uint64_t cookie[2] = {0, 0};
};

void BenchRpcTool(uint32_t threads, uint32_t perThread, uint32_t window)
{
    util::RpcClientTool<BenchRecorder> tool;
    std::atomic_uint64_t found = 0;
    std::atomic_bool go = false;
    std::vector<std::thread> workers;
    for (uint32_t tt = 0; tt < threads; ++tt) {
        workers.emplace_back([&perThread, &go, &window, &tool, &found, tt]() {
            const uint32_t base = tt * perThread;
            uint64_t localFound = 0;
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            // Keep `window` requests in flight, answering the oldest one.
            for (uint32_t ii = 0; ii < perThread + window; ++ii) {
                if (ii < perThread) {
                    tool.Record(base + ii, std::chrono::seconds(1), BenchRecorder{ii, ii, {ii, tt}});
                }
                if (ii >= window && tool.GetRecord(base + ii - window)) {
                    ++localFound;
                }
            }
            found += localFound;
        });
    }
    const auto start = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto& t : workers) {
        t.join();
    }
    const double sec = SecondsSince(start);
    const uint64_t total = static_cast<uint64_t>(threads) * perThread;
    if (found.load() != total) {
        // Best effort: a failed write to stderr is not reported further.
        static_cast<void>(std::fprintf(stderr, "rpc tool lost records: %lu of %lu\n",
                                       static_cast<unsigned long>(found.load()), static_cast<unsigned long>(total)));
        std::exit(1);
    }
    Report("rpc_tool_t" + std::to_string(threads) + "_w" + std::to_string(window), total / sec / 1e6, "Mpair/s");
}

} // namespace
} // namespace ibmw::runtime::core::executor

int main(int argc, char** argv)
{
    using namespace ibmw::runtime::core::executor;

    // Usage: ibmw_selfdev_e2e_bench [scale] [dispatch|co|rpc]
    // scale shrinks the iteration counts (e.g. 0.1 for a smoke run); the
    // second argument runs only one group (all groups by default).
    const double scale = (argc > 1) ? std::atof(argv[1]) : 1.0;
    const std::string group = (argc > 2) ? argv[2] : "";
    auto n = [scale](double v) { return static_cast<uint64_t>(v * scale) + 1; };
    auto enabled = [&group](const char* name) { return group.empty() || group == name; };

#if defined(IBMW_SELFDEV_CONCURRENT)
    std::printf("CONFIG concurrent=selfdev\n");
#else
    std::printf("CONFIG concurrent=tbb\n");
#endif
#if defined(IBMW_EXECUTOR_USE_SELFDEV_CORO)
    std::printf("CONFIG coro=selfdev\n");
#elif defined(IBMW_EXECUTOR_USE_STDEXEC)
    std::printf("CONFIG coro=stdexec\n");
#else
    std::printf("CONFIG coro=unifex\n");
#endif

    if (enabled("dispatch")) {
        for (uint32_t producers : {1u, 4u, 8u}) {
            BenchDispatch(producers, n(4e6));
        }
    }
    if (enabled("co")) {
        BenchCoHops<ParallelExecutor>("parallel", n(2e5), 1, 1);
        BenchCoHops<ParallelExecutor>("parallel", n(1e6), 8, 4);
        BenchCoHops<ThreadPoolExecutor>("asio", n(2e5), 1, 1);
        BenchCoHops<ThreadPoolExecutor>("asio", n(1e6), 8, 4);
    }
    if (enabled("rpc")) {
        BenchRpcTool(4, static_cast<uint32_t>(n(1e6)), 1);
        BenchRpcTool(4, static_cast<uint32_t>(n(1e6)), 1024);
    }
    return 0;
}
