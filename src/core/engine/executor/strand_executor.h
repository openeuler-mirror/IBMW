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

#include "engine/executor/executor_base.h"
#include "base/log_util.h"

#include "yaml-cpp/yaml.h"

#include "asio.hpp"

namespace ibmw::runtime::core::executor {

class StrandExecutor : public ExecutorBase {
public:
    struct Options {
        std::string bind_thread_pool_executor_name;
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

    using GetAsioHandle = std::function<asio::io_context*(std::string_view)>;

public:
    StrandExecutor() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~StrandExecutor() override = default;

    void Initialize(std::string_view name, YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    std::string_view Type() const noexcept override { return "strand"; }
    std::string_view Name() const noexcept override { return name_; }

    bool ThreadSafe() const noexcept override { return true; }
    bool IsInCurrentExecutor() const noexcept override { return false; }
    bool SupportsTimedDispatch() const noexcept override { return true; }

    void Dispatch(ibmw::executor::Task&& task) noexcept override;

    std::chrono::system_clock::time_point Now() const noexcept override;
    void DispatchAt(std::chrono::system_clock::time_point tp, ibmw::executor::Task&& task) noexcept override;

    void RegisterGetAsioHandle(GetAsioHandle&& handle);

    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

private:
    template <class Timer>
    void WaitTimer(const std::shared_ptr<Timer>& timerPtr, ibmw::executor::Task&& task);

    std::string name_;
    Options options_;
    std::atomic<State> state_ = State::kPreInit;
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    std::chrono::system_clock::time_point start_sys_tp_;
    std::chrono::steady_clock::time_point start_std_tp_;

    GetAsioHandle get_asio_handle_;

    using Strand = asio::strand<asio::io_context::executor_type>;
    std::unique_ptr<Strand> strand_ptr_;
};

} // namespace ibmw::runtime::core::executor
