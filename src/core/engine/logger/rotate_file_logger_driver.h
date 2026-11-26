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

#include <fstream>
#include <regex>
#include <shared_mutex>
#include <unordered_map>
#include "cpp/executor/executor.h"
#include "cpp/executor/timer.h"
#include "engine/logger/crash_flush.h"
#include "engine/logger/formatter.h"
#include "engine/logger/logger_driver_base.h"
#include "engine/logger/os.h"
#include "base/string_util.h"

namespace ibmw::runtime::core::logger {

class RotateFileLoggerDriver : public LoggerDriverBase {
public:
    struct Options {
        std::string path = "./log";
        std::string filename = "ibmw.log";
        uint32_t max_file_size_m = 16;
        uint32_t max_file_num = 100;
        std::string module_filter = "(.*)";
        std::string pattern;
        bool enable_sync = false;
        uint32_t sync_interval_ms = 30000; // default: 30 s
        std::string sync_executor_name = "";
        bool suffix_with_timestamp = true;
    };

public:
    RotateFileLoggerDriver() = default;
    ~RotateFileLoggerDriver() override;

    std::string_view Type() const noexcept override { return "rotate_file"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override {}
    void Shutdown() override
    {
        run_flag_.store(false);

        if (sync_timer_) {
            sync_timer_->Cancel();
        }
    }

    // Runs on the log executor after the entries queued so far (bounded wait).
    void Flush() noexcept override;

    bool FlushForCrash(std::chrono::steady_clock::time_point deadline) noexcept override
    {
        if (!run_flag_.load()) {
            return false;
        }
        // Runs after the queued writes, on the thread that owns ofs_ / file_.
        return FlushOnLogExecutor(log_executor_, [this]() { FlushStreams(); }, deadline);
    }

    void RegisterGetExecutorFunc(const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
    {
        get_executor_func_ = getExecutorFunc;
    }

    bool AllowDuplicates() const noexcept override { return true; }

    void Log(const LogDataWrapper& logDataWrapper) noexcept override;

private:
    bool OpenNewFile();
    void WriteStreamLine(const std::string& logDataStr);
    void WriteFileLine(const std::string& logDataStr);
    // Writes out ofs_ / file_; only on the log executor.
    void FlushStreams() noexcept;
    void CleanLogFile();
    uint32_t GetNextIndex();
    bool CheckLog(const LogDataWrapper& logDataWrapper);
    void Rename();

private:
    Options options_;
    std::function<ibmw::executor::ExecutorHandle(std::string_view)> get_executor_func_;
    ibmw::executor::ExecutorHandle log_executor_;
    ibmw::executor::ExecutorHandle timer_executor_;

    std::string base_file_name_;
    std::ofstream ofs_;
    int64_t max_file_size_bytes_ = 0; // 64 bit: max_file_size_m may be >= 4096

    std::atomic_bool run_flag_ = false;

    std::shared_mutex module_filter_map_mutex_;
    std::unordered_map<std::string, bool, ibmw::common::util::StringHash, std::equal_to<>> module_filter_map_;
    LogFormatter formatter_;
    std::string pattern_ = "%l %c.%f [%n] %v (%G:%R)";
    std::regex compiled_module_filter_; // Pre-compiled from options_.module_filter

    std::shared_ptr<ibmw::executor::TimerBase> sync_timer_;

    FILE* file_ = nullptr; // used for fsync()
};

} // namespace ibmw::runtime::core::logger
