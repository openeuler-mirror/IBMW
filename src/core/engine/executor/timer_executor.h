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

#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>

#include "cpp/executor/executor.h"
#include "engine/executor/executor_base.h"
#include "base/log_util.h"

namespace ibmw::runtime::core::executor {

class TimerExecutor : public ExecutorBase {
public:
    struct Options {
        std::string bind_executor;
        std::chrono::nanoseconds dt = std::chrono::microseconds(100000); // 100 ms
        std::vector<size_t> wheel_size = {100, 360};                     // 1 h
        std::string thread_sched_policy;
        std::vector<uint32_t> thread_bind_cpu;
        bool use_system_clock = false;
    };

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    TimerExecutor() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~TimerExecutor() override = default;

    void Initialize(std::string_view name, YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    std::string_view Type() const noexcept override { return "timer"; }
    std::string_view Name() const noexcept override { return name_; }

    bool ThreadSafe() const noexcept override { return thread_safe_; }
    bool IsInCurrentExecutor() const noexcept override;
    bool SupportsTimedDispatch() const noexcept override { return true; }

    void Dispatch(ibmw::executor::Task&& task) noexcept override;

    std::chrono::system_clock::time_point Now() const noexcept override;
    void DispatchAt(std::chrono::system_clock::time_point tp, ibmw::executor::Task&& task) noexcept override;

    void RegisterGetExecutorFunc(
        const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

private:
    void TimerLoop();
    [[gnu::cold, gnu::noinline]] void WarnTimedTaskDropped() const noexcept;

    struct TaskWithTimestamp {
        uint64_t tick_count; // Tick count since start_time
        ibmw::executor::Task task;
    };

    using TaskList = std::list<TaskWithTimestamp>;

    struct TimingWheelTool {
        uint64_t current_pos;
        uint64_t scale;
        uint64_t unit;  // ticks per slot (the scale of the level below)
        uint64_t limit; // first tick that does not fit into this level yet (levels >= 1)
        std::vector<TaskList> wheel;
        std::function<void()> borrow_func;

        TaskList Tick()
        {
            TaskList taskList;
            taskList.swap(wheel[current_pos]);

            ++current_pos;
            if (current_pos == wheel.size()) [[unlikely]] {
                current_pos = 0;
                borrow_func();
            }

            return taskList;
        }
    };

private:
    void BorrowSlot(size_t ii);
    void SleepOneTick(std::chrono::steady_clock::time_point& lastLoopStdTp,
                      std::chrono::system_clock::time_point& lastLoopSysTp);
    void RunImmediateTasks();
    void RunTickTasks();

    std::string name_;
    Options options_;
    std::atomic<State> state_ = State::kPreInit;
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    std::function<ibmw::executor::ExecutorHandle(std::string_view)> get_executor_func_;
    ibmw::executor::ExecutorHandle bind_executor_ref_;
    bool thread_safe_ = true;

    uint64_t dt_count_;

    uint64_t start_time_point_ = 0;
    std::atomic_bool start_flag_ = false;

    mutable std::shared_mutex tick_mutex_;
    uint64_t current_tick_count_ = 0;
    std::vector<TimingWheelTool> timing_wheel_vec_;
    uint64_t timing_task_map_pos_ = 0;
    std::unordered_map<uint64_t, TaskList> timing_task_map_;
    uint64_t timing_task_map_unit_ = 1; // ticks per far map key

    mutable std::mutex imd_mutex_;
    std::queue<ibmw::executor::Task> imd_queue_;

    std::unique_ptr<std::thread> timer_thread_ptr_;
    std::atomic<std::thread::id> tid_{};
};

} // namespace ibmw::runtime::core::executor
