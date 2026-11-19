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

#include <iostream>
#include <regex>
#include <shared_mutex>
#include <unordered_map>

#include "cpp/executor/executor.h"
#include "engine/logger/crash_flush.h"
#include "engine/logger/formatter.h"
#include "engine/logger/logger_driver_base.h"
#include "base/string_util.h"

namespace ibmw::runtime::core::logger {

class ConsoleLoggerDriver : public LoggerDriverBase {
public:
    struct Options {
        bool print_color = true;
        std::string module_filter = "(.*)";
        std::string pattern;
    };

public:
    ConsoleLoggerDriver() = default;
    ~ConsoleLoggerDriver() override = default;

    std::string_view Type() const noexcept override { return "console"; }

    void Initialize(YAML::Node options_node) override;
    void Start() override {}
    void Shutdown() override { run_flag_.store(false); }

    void Flush() noexcept override;

    bool FlushForCrash(std::chrono::steady_clock::time_point deadline) noexcept override
    {
        if (!run_flag_.load()) {
            return false;
        }
        return FlushOnLogExecutor(log_executor_, []() { std::cout.flush(); }, deadline);
    }

    void RegisterGetExecutorFunc(
        const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& get_executor_func)
    {
        get_executor_func_ = get_executor_func;
    }

    bool AllowDuplicates() const noexcept override { return false; }

    void Log(const LogDataWrapper& log_data_wrapper) noexcept override;

private:
    bool CheckLog(const LogDataWrapper& log_data_wrapper);

private:
    Options options_;
    std::function<ibmw::executor::ExecutorHandle(std::string_view)> get_executor_func_;
    ibmw::executor::ExecutorHandle log_executor_;
    std::atomic_bool run_flag_ = false;

    std::shared_mutex module_filter_map_mutex_;
    std::unordered_map<std::string, bool, ibmw::common::util::StringHash, std::equal_to<>> module_filter_map_;

    LogFormatter formatter_;
    std::string pattern_ = "%l %c.%f [%n] %v (%G:%R)";
    std::regex compiled_module_filter_; // Pre-compiled from options_.module_filter
};

} // namespace ibmw::runtime::core::logger
