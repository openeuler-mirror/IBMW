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
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "engine/executor/executor_base.h"
#include "base/log_util.h"

#include "yaml-cpp/yaml.h"

#include "asio.hpp"

namespace ibmw::runtime::core::executor {

class ThreadPoolExecutor : public ExecutorBase {
public:
    struct Options {
        uint32_t thread_num = 1;
        std::string thread_sched_policy;
        std::vector<uint32_t> thread_bind_cpu;
        std::chrono::nanoseconds timeout_alarm_threshold_us = std::chrono::seconds(1);
        bool use_system_clock = false;
        int32_t timeout_alarm_interval_ms = 1000;
    };

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    ThreadPoolExecutor() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~ThreadPoolExecutor() override = default;

    void Initialize(std::string_view name, YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    std::string_view Type() const noexcept override { return "thread_pool"; }
    std::string_view Name() const noexcept override { return name_; }

    bool ThreadSafe() const noexcept override { return (options_.thread_num == 1); }
    bool IsInCurrentExecutor() const noexcept override;
    bool SupportsTimedDispatch() const noexcept override { return true; }

    void Dispatch(ibmw::executor::Task&& task) noexcept override;

    std::chrono::system_clock::time_point Now() const noexcept override;
    void DispatchAt(std::chrono::system_clock::time_point tp, ibmw::executor::Task&& task) noexcept override;

    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    asio::io_context* IOCTX() { return io_ptr_.get(); }

private:
    void WorkerLoop(uint32_t ii);
    template <class Timer>
    void WaitTimer(const std::shared_ptr<Timer>& timerPtr, ibmw::executor::Task&& task);

    std::string name_;
    Options options_;
    std::atomic<State> state_ = State::kPreInit;
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    std::chrono::system_clock::time_point start_sys_tp_;
    std::chrono::steady_clock::time_point start_std_tp_;

    std::unique_ptr<asio::io_context> io_ptr_;
    std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> work_guard_ptr_;

    static thread_local const ThreadPoolExecutor* tl_current_executor_;
    std::list<std::thread> threads_;

    // Worker threads still inside io_context::run(); Shutdown() waits on it
    // with a bounded grace period before forcing io_context::stop().
    std::mutex exit_mutex_;
    std::condition_variable exit_cv_;
    uint32_t running_threads_ = 0;
    // YAML option 'shutdown_grace_ms' (kept out of Options so the installed
    // layout of existing members does not change). Negative: wait forever.
    int32_t shutdown_grace_ms_ = 1000;
};

} // namespace ibmw::runtime::core::executor
