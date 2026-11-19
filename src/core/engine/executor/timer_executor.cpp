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

#include "engine/executor/timer_executor.h"
#include "engine/thread_tools.h"
#include "base/time_util.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::executor::TimerExecutor::Options> {
    using Options = ibmw::runtime::core::executor::TimerExecutor::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["bind_executor"] = rhs.bind_executor;
        node["dt_us"] = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(rhs.dt).count());
        node["wheel_size"] = rhs.wheel_size;
        node["thread_sched_policy"] = rhs.thread_sched_policy;
        node["thread_bind_cpu"] = rhs.thread_bind_cpu;
        node["use_system_clock"] = rhs.use_system_clock;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["bind_executor"]) {
            rhs.bind_executor = node["bind_executor"].as<std::string>();
        }
        if (node["dt_us"]) {
            rhs.dt = std::chrono::microseconds(node["dt_us"].as<uint64_t>());
        }
        if (node["wheel_size"]) {
            rhs.wheel_size = node["wheel_size"].as<std::vector<size_t>>();
        }
        if (node["thread_sched_policy"]) {
            rhs.thread_sched_policy = node["thread_sched_policy"].as<std::string>();
        }
        if (node["thread_bind_cpu"]) {
            rhs.thread_bind_cpu = node["thread_bind_cpu"].as<std::vector<uint32_t>>();
        }
        if (node["use_system_clock"]) {
            rhs.use_system_clock = node["use_system_clock"].as<bool>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::executor {

void TimerExecutor::Initialize(std::string_view name, YAML::Node optionsNode)
{
    MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "TimerExecutor can only be initialized once.");

    name_ = std::string(name);

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    if (!options_.bind_executor.empty()) {
        bind_executor_ref_ = get_executor_func_(options_.bind_executor);

        MW_REQUIRE(bind_executor_ref_, "Can not get executor {}.", options_.bind_executor);

        MW_REQUIRE(bind_executor_ref_.Name() != Name(), "Bind executor '{}' is self!", options_.bind_executor);

        thread_safe_ = bind_executor_ref_.ThreadSafe();
    }

    dt_count_ = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(options_.dt).count());

    // dt_count_ and every wheel size are used as divisors on the dispatch path.
    MW_REQUIRE(dt_count_ > 0, "Timer executor '{}': dt_us must be greater than 0.", name_);
    MW_REQUIRE(!options_.wheel_size.empty(), "Timer executor '{}': wheel_size must not be empty.", name_);
    for (size_t sz : options_.wheel_size) {
        MW_REQUIRE(sz >= 2, "Timer executor '{}': every wheel_size entry must be at least 2.", name_);
    }

    uint64_t curScale = 1;
    for (size_t ii = 0; ii < options_.wheel_size.size(); ++ii) {
        uint64_t startPos = (ii == 0) ? 0 : 1;
        const uint64_t unit = curScale;
        timing_wheel_vec_.emplace_back(
            TimingWheelTool{.current_pos = startPos,
                            .scale = (curScale *= options_.wheel_size[ii]),
                            .unit = unit,
                            // Slot 0 counts as pulled: the next wheel_size slots are free.
                            .limit = (options_.wheel_size[ii] + 1) * unit,
                            .wheel = std::vector<TaskList>(options_.wheel_size[ii]),
                            .borrow_func = [ii, this]() {
                                TaskList taskList;
                                if (ii < options_.wheel_size.size() - 1) {
                                    // A slot of the level above is pulled down here, before it
                                    // starts (when every level below wraps): one more slot of it is
                                    // free from now on.
                                    auto& upper = timing_wheel_vec_[ii + 1];
                                    upper.limit += upper.unit;
                                    taskList = upper.Tick();
                                } else {
                                    auto itr = timing_task_map_.find(timing_task_map_pos_);
                                    ++timing_task_map_pos_;
                                    if (itr != timing_task_map_.end()) {
                                        taskList = std::move(itr->second);
                                        timing_task_map_.erase(itr);
                                    }
                                }

                                // Slot of a task within this level: its tick in units of the
                                // level below, as in DispatchAt().
                                auto& level = timing_wheel_vec_[ii];
                                while (!taskList.empty()) {
                                    auto itr = taskList.begin();
                                    auto& curList = level.wheel[(itr->tick_count / level.unit) % level.wheel.size()];
                                    curList.splice(curList.end(), taskList, itr);
                                }
                            }});
    }

    timing_task_map_pos_ = 1;
    timing_task_map_unit_ = curScale;

    optionsNode = options_;
}

void TimerExecutor::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    timer_thread_ptr_ = std::make_unique<std::thread>(std::bind(&TimerExecutor::TimerLoop, this));

    start_flag_.wait(false);
}

void TimerExecutor::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    if (timer_thread_ptr_ && timer_thread_ptr_->joinable()) {
        timer_thread_ptr_->join();
    }

    timer_thread_ptr_.reset();
    // The dropped tasks are destroyed after the lock is released: a task's
    // destructor may call back into this executor.
    decltype(timing_task_map_) droppedMap;
    decltype(timing_wheel_vec_) droppedWheels;
    {
        // DispatchAt() checks start_flag_ under this lock.
        std::unique_lock<std::shared_mutex> lck(tick_mutex_);
        start_flag_.store(false, std::memory_order_relaxed);
        droppedMap.swap(timing_task_map_);
        droppedWheels.swap(timing_wheel_vec_);
    }
    get_executor_func_ = nullptr;
}

bool TimerExecutor::IsInCurrentExecutor() const noexcept
{
    try {
        return bind_executor_ref_ ? bind_executor_ref_.IsInCurrentExecutor()
                                  : (tid_.load(std::memory_order_relaxed) == std::this_thread::get_id());
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
    return false;
}

void TimerExecutor::Dispatch(ibmw::executor::Task&& task) noexcept
{
    try {
        if (bind_executor_ref_) {
            bind_executor_ref_.Dispatch(std::move(task));
            return;
        }

        std::unique_lock<std::mutex> lck(imd_mutex_);
        imd_queue_.emplace(std::move(task));
    } catch (const std::exception& e) {
        MW_ERROR("TimeWheel executor '{}' execute Task get exception: {}", name_, e.what());
    }
}

std::chrono::system_clock::time_point TimerExecutor::Now() const noexcept
{
    std::shared_lock<std::shared_mutex> lck(tick_mutex_);

    return ibmw::common::util::GetTimePointFromTimestampNs(current_tick_count_ * dt_count_ + start_time_point_);
}

void TimerExecutor::DispatchAt(std::chrono::system_clock::time_point tp, ibmw::executor::Task&& task) noexcept
{
    try {
        const uint64_t tpNs = ibmw::common::util::GetTimestampNs(tp);

        std::unique_lock<std::shared_mutex> lck(tick_mutex_);

        // Before the timer thread has set the time origin, a task would be
        // scheduled against origin 0 and never run; after Shutdown() (which
        // clears the flag under this lock) the wheels are gone. start_flag_
        // (acquire) publishes start_time_point_.
        if (!start_flag_.load(std::memory_order_acquire)) [[unlikely]] {
            WarnTimedTaskDropped();
            return;
        }

        // Compare before subtracting: a time point before the start is due.
        if (tpNs < start_time_point_ || tpNs - start_time_point_ < current_tick_count_ * dt_count_) {
            lck.unlock();
            Dispatch(std::move(task));
            return;
        }

        const uint64_t targetTick = (tpNs - start_time_point_) / dt_count_;

        // Level 0 holds the next wheel_size[0] ticks. A slot of a higher level
        // is pulled one level down before it starts, so a task goes to the
        // first level whose slot for it is not pulled yet and comes up within
        // one rotation (target below the level's limit), otherwise to the far map.
        auto& level0 = timing_wheel_vec_[0];
        if (targetTick - current_tick_count_ < level0.wheel.size()) {
            level0.wheel[targetTick % level0.wheel.size()].emplace_back(TaskWithTimestamp{targetTick, std::move(task)});
            return;
        }
        for (size_t ii = 1; ii < timing_wheel_vec_.size(); ++ii) {
            auto& level = timing_wheel_vec_[ii];
            if (targetTick < level.limit) {
                // Unsorted: the pull-down assigns each task by its own tick; the order
                // within one tick is not guaranteed.
                level.wheel[(targetTick / level.unit) % level.wheel.size()].emplace_back(
                    TaskWithTimestamp{targetTick, std::move(task)});
                return;
            }
        }

        timing_task_map_[targetTick / timing_task_map_unit_].emplace_back(
            TaskWithTimestamp{targetTick, std::move(task)});
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void TimerExecutor::WarnTimedTaskDropped() const noexcept
{
    try {
        MW_WARN_INTERVAL(1000, "Timer executor '{}' is not running, timed task dropped.", name_);
    } catch (...) {
        // This function is noexcept; a failed warning is not reported again.
    }
}

void TimerExecutor::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = getExecutorFunc;
}

void TimerExecutor::TimerLoop()
{
    tid_.store(std::this_thread::get_id(), std::memory_order_relaxed);

    std::string threadname = name_;

    try {
        ibmw::runtime::core::util::EnsureAltSignalStackForCurrentThread();
        ibmw::runtime::core::util::SetNameForCurrentThread(threadname);
        ibmw::runtime::core::util::BindCpuForCurrentThread(options_.thread_bind_cpu);
        ibmw::runtime::core::util::SetCpuSchedForCurrentThread(options_.thread_sched_policy);
    } catch (const std::exception& e) {
        MW_WARN("Set thread policy for time manipulator executor '{}' get exception, {}", Name(), e.what());
    }

    auto lastLoopSysTp = std::chrono::system_clock::now();
    auto lastLoopStdTp = std::chrono::steady_clock::now();

    // Record the initial time. Ticks follow the steady clock unless
    // use_system_clock is set, but Now() and DispatchAt() always speak system
    // time (like the thread pool executor), so system_clock::now() + d works.
    start_time_point_ = std::chrono::duration_cast<std::chrono::nanoseconds>(lastLoopSysTp.time_since_epoch()).count();

    start_flag_.store(true);
    start_flag_.notify_all();

    while (state_.load() != State::kShutdown) {
        try {
            // sleep a dt
            auto realDt = options_.dt;
            do {
                // Maximum sleep time
                static constexpr auto kMaxSleepDt = std::chrono::seconds(1);

                auto sleepTime = (realDt > kMaxSleepDt) ? kMaxSleepDt : realDt;
                realDt -= sleepTime;

                // A small optimization to prevent real_dt from being too small
                if (realDt.count() && options_.dt < kMaxSleepDt && realDt <= options_.dt) {
                    sleepTime += realDt;
                    realDt = std::chrono::nanoseconds(0);
                }

                if (!options_.use_system_clock) {
                    std::this_thread::sleep_until(
                        lastLoopStdTp +=
                        std::chrono::duration_cast<std::chrono::steady_clock::time_point::duration>(sleepTime));
                } else {
                    std::this_thread::sleep_until(
                        lastLoopSysTp +=
                        std::chrono::duration_cast<std::chrono::system_clock::time_point::duration>(sleepTime));
                }
            } while (state_.load() != State::kShutdown && realDt.count());

            // Perform an immediate task
            if (!bind_executor_ref_) {
                std::queue<ibmw::executor::Task> tmpQueue;

                imd_mutex_.lock();
                imd_queue_.swap(tmpQueue);
                imd_mutex_.unlock();

                while (!tmpQueue.empty()) {
                    auto& task = tmpQueue.front();

                    try {
                        task();
                    } catch (const std::exception& e) {
                        MW_FATAL("Time wheel executor run task get exception, {}", e.what());
                    }

                    tmpQueue.pop();
                }
            }

            // Advance the time wheel by one tick
            tick_mutex_.lock();

            // Take out the task
            TaskList taskList = timing_wheel_vec_[0].Tick();

            // Update time point BEFORE dispatching tasks, so that Now() and
            // DispatchAt() see the current tick during task execution.
            ++current_tick_count_;

            tick_mutex_.unlock();

            // Perform tasks (outside the lock)
            for (auto& itr : taskList) {
                if (bind_executor_ref_) {
                    bind_executor_ref_.Dispatch(std::move(itr.task));
                } else {
                    try {
                        itr.task();
                    } catch (const std::exception& e) {
                        MW_FATAL("Time wheel executor run task get exception, {}", e.what());
                    }
                }
            }
        } catch (const std::exception& e) {
            MW_FATAL("Time manipulator executor '{}' run loop get exception, {}", Name(), e.what());
        }
    }
}
} // namespace ibmw::runtime::core::executor
