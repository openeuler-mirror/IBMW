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

#include "engine/executor/parallel_executor.h"
#include "engine/thread_tools.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::executor::ParallelExecutor::Options> {
    using Options = ibmw::runtime::core::executor::ParallelExecutor::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["thread_num"] = rhs.thread_num;
        node["thread_sched_policy"] = rhs.thread_sched_policy;
        node["thread_bind_cpu"] = rhs.thread_bind_cpu;
        node["queue_threshold"] = rhs.queue_threshold;
        node["threshold_alarm_interval_ms"] = rhs.threshold_alarm_interval_ms;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["thread_num"]) {
            rhs.thread_num = node["thread_num"].as<uint32_t>();
        }
        if (node["thread_sched_policy"]) {
            rhs.thread_sched_policy = node["thread_sched_policy"].as<std::string>();
        }
        if (node["thread_bind_cpu"]) {
            rhs.thread_bind_cpu = node["thread_bind_cpu"].as<std::vector<uint32_t>>();
        }
        if (node["queue_threshold"]) {
            rhs.queue_threshold = node["queue_threshold"].as<uint32_t>();
        }
        if (node["threshold_alarm_interval_ms"]) {
            rhs.threshold_alarm_interval_ms = node["threshold_alarm_interval_ms"].as<int32_t>();
        }

        return true;
    }
};

} // namespace YAML

namespace ibmw::runtime::core::executor {

thread_local const ParallelExecutor* ParallelExecutor::tl_current_executor_ = nullptr;

void ParallelExecutor::Initialize(std::string_view name, YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "ParallelExecutor can only be initialized once.");

    name_ = std::string(name);
    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // Warn once the queue reaches 95% of its capacity.
    constexpr double queueWarnRatio = 0.95;
    queue_threshold_ = options_.queue_threshold;
    queue_warn_threshold_ = queue_threshold_ * queueWarnRatio;

    MW_REQUIRE(options_.thread_num > 0, "Invalide tbb pool executor options, thread num is zero.");

    for (uint32_t ii = 0; ii < options_.thread_num; ++ii) {
        threads_.emplace_back([this, ii] {
            ++work_thread_num_;

            tl_current_executor_ = this;

            std::string threadname = name_;
            if (options_.thread_num > 1) {
                threadname = threadname + "." + std::to_string(ii);
            }

            try {
                util::EnsureAltSignalStackForCurrentThread();
                util::SetNameForCurrentThread(threadname);
                util::BindCpuForCurrentThread(options_.thread_bind_cpu);
                util::SetCpuSchedForCurrentThread(options_.thread_sched_policy);
            } catch (const std::exception& e) {
                MW_WARN("Set thread policy for tbb pool executor '{}' get exception, {}", Name(), e.what());
            }

            ibmw::executor::Task task;
            while (true) {
#if defined(IBMW_SELFDEV_CONCURRENT)
                try {
                    while (qu_.TryPop(task)) {
                        task();
                        --queue_task_num_;
                    }
                } catch (const std::exception& e) {
                    MW_FATAL("Tbb pool executor '{}' run loop get exception, {}", Name(), e.what());
                }

                if (state_.load() == State::kShutdown) {
                    break;
                }

                try {
                    // Pop() returns false once Shutdown() aborted the queue.
                    if (qu_.Pop(task)) {
                        task();
                        --queue_task_num_;
                    }
                } catch (const std::exception& e) {
                    MW_FATAL("Tbb pool executor '{}' run loop get exception, {}", Name(), e.what());
                }
#else
                try {
                    while (qu_.try_pop(task)) {
                        task();
                        --queue_task_num_;
                    }
                } catch (const std::exception& e) {
                    MW_FATAL("Tbb pool executor '{}' run loop get exception, {}", Name(), e.what());
                }

                if (state_.load() == State::kShutdown) {
                    break;
                }

                try {
                    qu_.pop(task);
                    task();
                    --queue_task_num_;
                } catch (const tbb::user_abort& e) {
                    // The task group was cancelled on shutdown; nothing is left to do.
                } catch (const std::exception& e) {
                    MW_FATAL("Tbb pool executor '{}' run loop get exception, {}", Name(), e.what());
                }
#endif
            }

            tl_current_executor_ = nullptr;

            --work_thread_num_;
        });
    }

    optionsNode = options_;
}

void ParallelExecutor::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void ParallelExecutor::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    constexpr std::chrono::milliseconds workerExitPollInterval{50};
    while (work_thread_num_.load()) {
#if defined(IBMW_SELFDEV_CONCURRENT)
        qu_.Abort(); // sticky: one call is enough, repeating is harmless
#else
        qu_.abort();
#endif
        std::this_thread::sleep_for(workerExitPollInterval);
    }

    for (auto itr = threads_.begin(); itr != threads_.end();) {
        if (itr->joinable()) {
            itr->join();
        }
        threads_.erase(itr++);
    }

    // A Dispatch() that passed its state check may have queued a task after the
    // workers' final try_pop; run such stragglers here rather than drop them.
    // (Lifecycle-only: keeps Dispatch() free of extra synchronization.)
    const auto* prevExecutor = tl_current_executor_;
    tl_current_executor_ = this;
    ibmw::executor::Task task;
#if defined(IBMW_SELFDEV_CONCURRENT)
    while (qu_.TryPop(task)) { // still drains after Abort()
#else
    while (qu_.try_pop(task)) {
#endif
        task();
        --queue_task_num_;
    }
    tl_current_executor_ = prevExecutor;
}

bool ParallelExecutor::IsInCurrentExecutor() const noexcept
{
    return tl_current_executor_ == this;
}

void ParallelExecutor::Dispatch(ibmw::executor::Task&& task) noexcept
{
    auto curState = state_.load(std::memory_order_acquire);
    if (curState != State::kInit && curState != State::kStart) [[unlikely]] {
        MW_ERROR("Tbb pool executor '{}' can only execute task when state is 'Init' or 'Start'.", name_);

        return;
    }

    // Approximate pre-check: use load() for threshold test to avoid inflating
    // the counter before the task is actually inserted.
    uint32_t curQueueTaskNum = queue_task_num_.load(std::memory_order_relaxed);

    if (options_.threshold_alarm_interval_ms >= 0 && curQueueTaskNum >= queue_threshold_) [[unlikely]] {
        MW_WARN_INTERVAL(static_cast<uint64_t>(options_.threshold_alarm_interval_ms),
                         "The number of tasks in the tbb pool executor '{}' has reached the threshold '{}', the task "
                         "will not be delivered.",
                         name_, queue_threshold_);
        return;
    }

    if (options_.threshold_alarm_interval_ms >= 0 && curQueueTaskNum >= queue_warn_threshold_) [[unlikely]] {
        MW_WARN_INTERVAL(
            static_cast<uint64_t>(options_.threshold_alarm_interval_ms),
            "The number of tasks in the tbb pool executor '{}' is about to reach the threshold: '{} / {}'.", name_,
            curQueueTaskNum, queue_threshold_);
    }

    // Count before inserting: a worker may pop and decrement the task before
    // this thread runs another instruction, which would otherwise wrap the
    // unsigned counter and make the threshold check reject tasks.
    ++queue_task_num_;
    try {
#if defined(IBMW_SELFDEV_CONCURRENT)
        if (!qu_.Emplace(std::move(task))) [[unlikely]] {
            --queue_task_num_;
            MW_ERROR("Tbb pool executor '{}' can only execute task when state is 'Init' or 'Start'.", name_);
            return;
        }
#else
        qu_.emplace(std::move(task));
#endif
    } catch (const std::exception& e) {
        --queue_task_num_;
        MW_ERROR("Tbb pool executor '{}' execute task get exception, {}", name_, e.what());
    }
}

std::chrono::system_clock::time_point ParallelExecutor::Now() const noexcept
{
    MW_ERROR("Tbb pool executor '{}' does not support timer schedule.", Name());
    return std::chrono::system_clock::time_point();
}

void ParallelExecutor::DispatchAt(std::chrono::system_clock::time_point tp, ibmw::executor::Task&& task) noexcept
{
    MW_ERROR("Tbb pool executor '{}' does not support timer schedule.", Name());
}

} // namespace ibmw::runtime::core::executor
