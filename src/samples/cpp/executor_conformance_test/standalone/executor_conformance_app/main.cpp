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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "engine/engine.h"

using namespace std::chrono_literals;
using ibmw::executor::ExecutorHandle;
using ibmw::runtime::core::Engine;

static int g_pass = 0;
static int g_fail = 0;

static std::vector<std::string>& TempConfigFiles()
{
    static std::vector<std::string> paths;
    return paths;
}

struct TempConfigCleanup {
    ~TempConfigCleanup()
    {
        for (const auto& path : TempConfigFiles()) {
            static_cast<void>(std::remove(path.c_str())); // best effort cleanup at exit
        }
    }
};

#define TEST_ASSERT(cond, msg)                                                                           \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            std::cout << "  FAIL: " << (msg) << " [" << __FILE__ << ":" << __LINE__ << "]" << std::endl; \
            ++g_fail;                                                                                    \
            return false;                                                                                \
        }                                                                                                \
    } while (0)

#define TEST_ASSERT_OR_SHUTDOWN(cond, msg, engine, future)                                               \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            (engine).Shutdown();                                                                         \
            (future).wait();                                                                             \
            std::cout << "  FAIL: " << (msg) << " [" << __FILE__ << ":" << __LINE__ << "]" << std::endl; \
            ++g_fail;                                                                                    \
            return false;                                                                                \
        }                                                                                                \
    } while (0)

static void TestCase(std::string_view name)
{
    std::cout << "--- Test: " << name << " ---" << std::endl;
}

static void TestPass(std::string_view name)
{
    std::cout << "  PASS: " << name << std::endl;
    ++g_pass;
}

static std::string TempDir()
{
    if (const char* tmpdir = std::getenv("TMPDIR"); tmpdir != nullptr && *tmpdir != '\0') {
        return tmpdir;
    }
    return "/tmp";
}

static std::string WriteConfig(const std::string& name, const std::string& body)
{
    const std::string path =
        TempDir() + "/ibmw_executor_conformance_" + std::to_string(getpid()) + "_" + name + ".yaml";
    std::ofstream f(path);
    if (!f) {
        throw std::runtime_error("failed to open config file " + path);
    }
    f << body;
    if (!f) {
        throw std::runtime_error("failed to write config file " + path);
    }
    f.close();
    TempConfigFiles().push_back(path);
    return path;
}

static bool FileExists(const std::string& path)
{
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static std::string FirstExistingFile(const std::vector<std::string>& paths)
{
    for (const auto& path : paths) {
        if (FileExists(path)) {
            return path;
        }
    }
    return {};
}

static bool WaitUntil(const std::function<bool()>& pred, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

static bool WaitCv(std::mutex& mutex, std::condition_variable& cv, const std::function<bool()>& pred,
                   std::chrono::milliseconds timeout = 2s)
{
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, timeout, pred);
}

static std::string PositiveConfig()
{
    return R"(ibmw:
  logging:
    core_level: ERROR
  scheduling:
    executors:
      - name: tp1
        type: thread_pool
        options:
          thread_num: 1
          timeout_alarm_interval_ms: -1
      - name: tp4
        type: thread_pool
        options:
          thread_num: 4
          timeout_alarm_interval_ms: -1
      - name: strand_on_tp4
        type: strand
        options:
          bind_thread_pool_executor_name: tp4
          timeout_alarm_interval_ms: -1
      - name: dedicated_fifo
        type: dedicated
      - name: parallel4
        type: parallel
        options:
          thread_num: 4
      - name: timer_standalone
        type: timer
        options:
          dt_us: 2000
          wheel_size: [4, 4]
)";
}

static std::string TimeManipulatorConfig(const std::string& extensionPath)
{
    std::ostringstream out;
    out << "ibmw:\n"
           "  extensions:\n"
           "    items:\n"
           "      - name: time_manipulator_extension\n";
    out << "        path: " << extensionPath;
    out << "\n"
           "        options: {}\n"
           "  logging:\n"
           "    core_level: ERROR\n"
           "  scheduling:\n"
           "    executors:\n"
           "      - name: tm_bound_pool\n"
           "        type: thread_pool\n"
           "        options:\n"
           "          thread_num: 1\n"
           "          timeout_alarm_interval_ms: -1\n"
           "      - name: time_manip\n"
           "        type: time_manipulator\n"
           "        options:\n"
           "          bind_executor: tm_bound_pool\n"
           "          dt_us: 2000\n"
           "          init_ratio: 2.0\n"
           "          wheel_size: [4, 4]\n";
    return out.str();
}

static bool CheckThreadPool(ExecutorHandle& tp1, ExecutorHandle& tp4, Engine& engine, std::future<void>& fu)
{
    TEST_ASSERT(tp1.Type() == "thread_pool" && tp1.ThreadSafe(), "thread_pool thread_num=1 should be thread-safe");
    TEST_ASSERT(tp1.SupportsTimedDispatch(), "thread_pool should support timed dispatch");
    TEST_ASSERT(!tp4.ThreadSafe(), "thread_pool thread_num=4 should not be thread-safe");

    constexpr int kThreadPoolTasks = 64;
    std::atomic<int> tpCounter{0};
    std::mutex tpMutex;
    std::condition_variable tpCv;
    for (int i = 0; i < kThreadPoolTasks; ++i) {
        tp1.Dispatch([&tpCounter, &tpMutex, &tpCv] {
            // Count and notify under the lock: the waiter cannot see the last count and
            // return (ending the lifetime of tpMutex and tpCv) before this task is done with them.
            std::lock_guard<std::mutex> lock(tpMutex);
            if (tpCounter.fetch_add(1, std::memory_order_relaxed) + 1 == kThreadPoolTasks) {
                tpCv.notify_one();
            }
        });
    }
    TEST_ASSERT_OR_SHUTDOWN(
        WaitCv(tpMutex, tpCv, [&tpCounter] { return tpCounter.load(std::memory_order_relaxed) == kThreadPoolTasks; }),
        "thread_pool should execute all dispatched tasks", engine, fu);

    std::atomic<bool> tpTimerFired{false};
    tp1.DispatchAfter(10ms, [&tpTimerFired] { tpTimerFired.store(true, std::memory_order_release); });
    TEST_ASSERT_OR_SHUTDOWN(WaitUntil([&tpTimerFired] { return tpTimerFired.load(std::memory_order_acquire); }, 1s),
                            "thread_pool DispatchAfter should fire", engine, fu);
    return true;
}

// Strand tasks of several producers: each detects overlapping callbacks and
// does a non-atomic increment.
struct StrandRun {
    static constexpr int kProducerThreads = 4;
    static constexpr int kStrandTasksPerProducer = 64;
    static constexpr int kStrandTasks = kProducerThreads * kStrandTasksPerProducer;

    int strandCounter = 0;
    int finalStrandCounter = -1;
    std::atomic<int> strandDone{0};
    std::atomic<int> activeStrandTasks{0};
    std::atomic<bool> strandOverlap{false};
    std::mutex strandMutex;
    std::condition_variable strandCv;

    void RunTask()
    {
        if (activeStrandTasks.fetch_add(1, std::memory_order_acq_rel) != 0) {
            strandOverlap.store(true, std::memory_order_release);
        }
        const int next = strandCounter + 1;
        strandCounter = next;
        if (activeStrandTasks.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            strandOverlap.store(true, std::memory_order_release);
        }
        if (strandDone.fetch_add(1, std::memory_order_acq_rel) + 1 == kStrandTasks) {
            std::lock_guard<std::mutex> lock(strandMutex);
            finalStrandCounter = strandCounter;
            strandCv.notify_one();
        }
    }

    void Produce(ExecutorHandle& strand)
    {
        for (int i = 0; i < kStrandTasksPerProducer; ++i) {
            strand.Dispatch([this] { RunTask(); });
        }
    }
};

static bool CheckStrand(ExecutorHandle& strand, Engine& engine, std::future<void>& fu)
{
    TEST_ASSERT(strand.Type() == "strand" && strand.ThreadSafe(), "strand should report thread-safe");
    TEST_ASSERT(!strand.IsInCurrentExecutor(), "strand IsInCurrentExecutor is false by design");
    StrandRun run;
    std::vector<std::thread> producers;
    for (int p = 0; p < StrandRun::kProducerThreads; ++p) {
        producers.emplace_back([&run, &strand] { run.Produce(strand); });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    TEST_ASSERT_OR_SHUTDOWN(WaitCv(run.strandMutex, run.strandCv, [&run] { return run.finalStrandCounter >= 0; }),
                            "strand should execute all producer tasks", engine, fu);
    TEST_ASSERT(!run.strandOverlap.load(std::memory_order_acquire), "strand should not run callbacks concurrently");
    TEST_ASSERT(run.finalStrandCounter == StrandRun::kStrandTasks, "strand should serialize non-atomic increments");
    return true;
}

static bool CheckDedicated(ExecutorHandle& dedicated, Engine& engine, std::future<void>& fu)
{
    TEST_ASSERT(dedicated.Type() == "dedicated" && dedicated.ThreadSafe(), "dedicated should report thread-safe");
    TEST_ASSERT(!dedicated.SupportsTimedDispatch(), "dedicated should not support timed dispatch");
    constexpr int kFifoTasks = 32;
    std::vector<int> order;
    std::mutex fifoMutex;
    std::condition_variable fifoCv;
    for (int i = 0; i < kFifoTasks; ++i) {
        dedicated.Dispatch([&fifoMutex, &order, &fifoCv, i] {
            std::lock_guard<std::mutex> lock(fifoMutex);
            order.push_back(i);
            if (static_cast<int>(order.size()) == kFifoTasks) {
                fifoCv.notify_one();
            }
        });
    }
    TEST_ASSERT_OR_SHUTDOWN(
        WaitCv(fifoMutex, fifoCv, [&order] { return static_cast<int>(order.size()) == kFifoTasks; }),
        "dedicated should execute FIFO tasks", engine, fu);
    for (int i = 0; i < kFifoTasks; ++i) {
        TEST_ASSERT(order[static_cast<size_t>(i)] == i, "dedicated task order should be FIFO");
    }
    return true;
}

static bool CheckParallel(ExecutorHandle& parallel, Engine& engine, std::future<void>& fu)
{
    TEST_ASSERT(parallel.Type() == "parallel" && !parallel.ThreadSafe(),
                "parallel thread_num=4 should not be thread-safe");
    TEST_ASSERT(!parallel.SupportsTimedDispatch(), "parallel should not support timed dispatch");
    constexpr int kParallelTasks = 128;
    std::atomic<int> parallelCounter{0};
    std::mutex parallelMutex;
    std::condition_variable parallelCv;
    for (int i = 0; i < kParallelTasks; ++i) {
        parallel.Dispatch([&parallelCounter, &parallelMutex, &parallelCv] {
            // Count and notify under the lock: the waiter cannot see the last count and
            // return (ending the lifetime of parallelMutex and parallelCv) before this task is done with them.
            std::lock_guard<std::mutex> lock(parallelMutex);
            if (parallelCounter.fetch_add(1, std::memory_order_relaxed) + 1 == kParallelTasks) {
                parallelCv.notify_one();
            }
        });
    }
    TEST_ASSERT_OR_SHUTDOWN(
        WaitCv(parallelMutex, parallelCv,
               [&parallelCounter] { return parallelCounter.load(std::memory_order_relaxed) == kParallelTasks; }),
        "parallel should execute all dispatched tasks", engine, fu);
    return true;
}

static bool CheckTimer(ExecutorHandle& timer, Engine& engine, std::future<void>& fu)
{
    TEST_ASSERT(timer.Type() == "timer" && timer.ThreadSafe(), "standalone timer should report thread-safe");
    TEST_ASSERT(timer.SupportsTimedDispatch(), "timer should support timed dispatch");
    const auto now1 = timer.Now();
    TEST_ASSERT(WaitUntil([&timer, &now1] { return timer.Now() >= now1; }, 20ms), "timer Now should be monotonic");
    const auto base = timer.Now();
    std::vector<int> timerOrder;
    std::mutex timerMutex;
    std::condition_variable timerCv;
    auto recordTimer = [&timerMutex, &timerOrder, &timerCv](int token) {
        std::lock_guard<std::mutex> lock(timerMutex);
        timerOrder.push_back(token);
        if (timerOrder.size() == 3U) {
            timerCv.notify_one();
        }
    };
    timer.DispatchAfter(2ms, [&recordTimer, token = 1] { recordTimer(token); });
    timer.DispatchAt(base + 8ms, [&recordTimer, token = 2] { recordTimer(token); });
    timer.DispatchAfter(12ms, [&recordTimer, token = 3] { recordTimer(token); });
    TEST_ASSERT_OR_SHUTDOWN(WaitCv(timerMutex, timerCv, [&timerOrder] { return timerOrder.size() == 3U; }),
                            "timer DispatchAfter/DispatchAt tasks should fire", engine, fu);
    TEST_ASSERT(timerOrder[0] <= timerOrder[1] && timerOrder[1] <= timerOrder[2],
                "timer callbacks should fire in non-decreasing expected order");
    TEST_ASSERT(timer.Now() >= now1, "timer Now should remain monotonic after callbacks");
    return true;
}

static bool TestPositiveExecutors()
{
    TestCase("positive executor conformance");

    try {
        Engine engine;
        Engine::Options options;
        options.cfg_file_path = WriteConfig("positive", PositiveConfig());
        engine.Initialize(options);
        auto fu = engine.AsyncStart();

        auto& bus = engine.GetExecutorBus();
        ExecutorHandle tp1 = bus.GetExecutor("tp1");
        ExecutorHandle tp4 = bus.GetExecutor("tp4");
        ExecutorHandle strand = bus.GetExecutor("strand_on_tp4");
        ExecutorHandle dedicated = bus.GetExecutor("dedicated_fifo");
        ExecutorHandle parallel = bus.GetExecutor("parallel4");
        ExecutorHandle timer = bus.GetExecutor("timer_standalone");

        TEST_ASSERT(tp1 && tp4 && strand && dedicated && parallel && timer,
                    "all configured executors should be reachable");
        if (!CheckThreadPool(tp1, tp4, engine, fu) || !CheckStrand(strand, engine, fu) ||
            !CheckDedicated(dedicated, engine, fu) || !CheckParallel(parallel, engine, fu) ||
            !CheckTimer(timer, engine, fu)) {
            return false;
        }

        engine.Shutdown();
        fu.wait();

        TestPass("positive executor conformance");
        return true;
    } catch (const std::exception& e) {
        std::cout << "  FAIL: exception: " << e.what() << std::endl;
        ++g_fail;
        return false;
    }
}

static bool CheckTimeManipulatorDispatch(ExecutorHandle& timeManip, ExecutorHandle& boundPool, Engine& engine,
                                         std::future<void>& fu)
{
    std::atomic<bool> dispatchFired{false};
    std::atomic<bool> ranOnBoundPool{false};
    std::mutex dispatchMutex;
    std::condition_variable dispatchCv;
    timeManip.Dispatch([&ranOnBoundPool, &boundPool, &dispatchFired, &dispatchMutex, &dispatchCv] {
        ranOnBoundPool.store(boundPool.IsInCurrentExecutor(), std::memory_order_release);
        // Set and notify under the lock, so the waiter cannot return before this task is done.
        std::lock_guard<std::mutex> lock(dispatchMutex);
        dispatchFired.store(true, std::memory_order_release);
        dispatchCv.notify_one();
    });
    TEST_ASSERT_OR_SHUTDOWN(
        WaitCv(dispatchMutex, dispatchCv, [&dispatchFired] { return dispatchFired.load(std::memory_order_acquire); }),
        "time_manipulator Dispatch should delegate to bound executor", engine, fu);
    TEST_ASSERT(ranOnBoundPool.load(std::memory_order_acquire),
                "time_manipulator callback should run on bound executor");
    return true;
}

static bool CheckTimeManipulatorTimer(ExecutorHandle& timeManip, Engine& engine, std::future<void>& fu)
{
    const auto now1 = timeManip.Now();
    std::this_thread::sleep_for(15ms);
    const auto now2 = timeManip.Now();
    TEST_ASSERT(now2 > now1, "time_manipulator Now should advance");

    std::atomic<bool> timerFired{false};
    std::mutex timerMutex;
    std::condition_variable timerCv;
    timeManip.DispatchAfter(16ms, [&timerFired, &timerMutex, &timerCv] {
        // Set and notify under the lock, so the waiter cannot return before this task is done.
        std::lock_guard<std::mutex> lock(timerMutex);
        timerFired.store(true, std::memory_order_release);
        timerCv.notify_one();
    });
    TEST_ASSERT_OR_SHUTDOWN(
        WaitCv(timerMutex, timerCv, [&timerFired] { return timerFired.load(std::memory_order_acquire); }),
        "time_manipulator DispatchAfter should fire", engine, fu);
    return true;
}

static std::string TimeManipulatorExtensionPath()
{
    return FirstExistingFile({
        "./libibmw_time_manipulator.so",
        "./lib/libibmw_time_manipulator.so",
        "./build/libibmw_time_manipulator.so",
    });
}

static bool TestTimeManipulatorExecutor()
{
    TestCase("time_manipulator extension executor conformance");

    const std::string extensionPath = TimeManipulatorExtensionPath();
    if (extensionPath.empty()) {
        std::cout << "  SKIP: libibmw_time_manipulator.so not available" << std::endl;
        return true;
    }

    try {
        Engine engine;
        Engine::Options options;
        options.cfg_file_path = WriteConfig("time_manipulator", TimeManipulatorConfig(extensionPath));
        engine.Initialize(options);
        auto fu = engine.AsyncStart();

        auto& bus = engine.GetExecutorBus();
        ExecutorHandle boundPool = bus.GetExecutor("tm_bound_pool");
        ExecutorHandle timeManip = bus.GetExecutor("time_manip");

        TEST_ASSERT(boundPool && timeManip, "time_manipulator executors should be reachable");
        TEST_ASSERT(timeManip.Type() == "time_manipulator", "executor type should be time_manipulator");
        TEST_ASSERT(timeManip.ThreadSafe(), "time_manipulator should mirror bound executor ThreadSafe");
        TEST_ASSERT(timeManip.SupportsTimedDispatch(), "time_manipulator should support timed dispatch");
        if (!CheckTimeManipulatorDispatch(timeManip, boundPool, engine, fu) ||
            !CheckTimeManipulatorTimer(timeManip, engine, fu)) {
            return false;
        }

        engine.Shutdown();
        fu.wait();

        TestPass("time_manipulator extension executor conformance");
        return true;
    } catch (const std::exception& e) {
        std::cout << "  FAIL: exception: " << e.what() << std::endl;
        ++g_fail;
        return false;
    }
}

static bool ExpectInitializeFailure(const std::string& name, const std::string& schedulingYaml)
{
    TestCase(name);
    try {
        Engine engine;
        Engine::Options options;
        options.cfg_file_path = WriteConfig(name, "ibmw:\n" + schedulingYaml);
        engine.Initialize(options);
        std::cout << "  FAIL: Initialize unexpectedly succeeded" << std::endl;
        ++g_fail;
        return false;
    } catch (const std::exception& e) {
        std::cout << "  expected exception: " << e.what() << std::endl;
        TestPass(name);
        return true;
    }
}

static bool ExpectFullConfigInitializeFailure(const std::string& name, const std::string& yaml)
{
    TestCase(name);
    try {
        Engine engine;
        Engine::Options options;
        options.cfg_file_path = WriteConfig(name, yaml);
        engine.Initialize(options);
        std::cout << "  FAIL: Initialize unexpectedly succeeded" << std::endl;
        ++g_fail;
        return false;
    } catch (const std::exception& e) {
        std::cout << "  expected exception: " << e.what() << std::endl;
        TestPass(name);
        return true;
    }
}

static std::string TimeManipulatorFailureConfig(const std::string& extensionPath, const std::string& executorYaml)
{
    std::ostringstream out;
    out << "ibmw:\n"
           "  extensions:\n"
           "    items:\n"
           "      - name: time_manipulator_extension\n";
    out << "        path: " << extensionPath;
    out << "\n"
           "        options: {}\n"
           "  logging:\n"
           "    core_level: ERROR\n"
           "  scheduling:\n"
           "    executors:\n";
    out << executorYaml;
    return out.str();
}

struct NegativeCase {
    const char* name;
    const char* schedulingYaml;
};

// Scheduling sections Initialize() must reject, in the order they are run.
static const NegativeCase kSchedulingNegativeCases[] = {
    {"duplicate_executor_name", R"(  scheduling:
    executors:
      - name: dup
        type: thread_pool
      - name: dup
        type: dedicated
)"},
    {"unknown_executor_type", R"(  scheduling:
    executors:
      - name: missing
        type: does_not_exist
)"},
    {"strand_missing_bind", R"(  scheduling:
    executors:
      - name: strand_bad
        type: strand
)"},
    {"strand_bind_missing", R"(  scheduling:
    executors:
      - name: strand_bad
        type: strand
        options:
          bind_thread_pool_executor_name: no_such_pool
)"},
    {"strand_bind_not_thread_pool", R"(  scheduling:
    executors:
      - name: dedicated_target
        type: dedicated
      - name: strand_bad
        type: strand
        options:
          bind_thread_pool_executor_name: dedicated_target
)"},
    {"parallel_thread_num_zero", R"(  scheduling:
    executors:
      - name: parallel_bad
        type: parallel
        options:
          thread_num: 0
)"},
    {"thread_pool_thread_num_zero", R"(  scheduling:
    executors:
      - name: pool_bad
        type: thread_pool
        options:
          thread_num: 0
)"},
    {"timer_bind_self", R"(  scheduling:
    executors:
      - name: timer_bad
        type: timer
        options:
          bind_executor: timer_bad
)"},
};

static bool TestNegativeCases()
{
    bool ok = true;
    for (const auto& negativeCase : kSchedulingNegativeCases) {
        ok &= ExpectInitializeFailure(negativeCase.name, negativeCase.schedulingYaml);
    }

    const std::string extensionPath = TimeManipulatorExtensionPath();
    if (!extensionPath.empty()) {
        ok &= ExpectFullConfigInitializeFailure(
            "time_manipulator_missing_bind", TimeManipulatorFailureConfig(extensionPath, R"(      - name: time_manip_bad
        type: time_manipulator
)"));
        ok &= ExpectFullConfigInitializeFailure(
            "time_manipulator_bind_missing", TimeManipulatorFailureConfig(extensionPath, R"(      - name: time_manip_bad
        type: time_manipulator
        options:
          bind_executor: missing_bound_executor
)"));
    }
    return ok;
}

int main()
{
    TempConfigCleanup cleanup;
    std::cout << "IBMW executor conformance standalone test" << std::endl;

    (void)TestPositiveExecutors();
    (void)TestTimeManipulatorExecutor();
    (void)TestNegativeCases();

    std::cout << "\nSummary: pass=" << g_pass << " fail=" << g_fail << std::endl;
    if (g_fail == 0) {
        std::cout << "ALL TESTS PASSED" << std::endl;
        return 0;
    }
    std::cout << "TESTS FAILED" << std::endl;
    return 1;
}
