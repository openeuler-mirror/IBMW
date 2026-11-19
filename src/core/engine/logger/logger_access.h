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
#include <functional>
#include <memory>
#include <thread>

#include <unistd.h> // gettid()

#include "c/logger/logger_base.h"
#include "engine/logger/logger_driver_base.h"

#if __GLIBC__ == 2 && __GLIBC_MINOR__ < 30
#include <sys/syscall.h>
#endif

namespace ibmw::runtime::core::logger {

#if defined(__GLIBC__) || defined(__OHOS__)
// Kernel thread id of the caller. glibc before 2.30 has no gettid() wrapper.
inline pid_t CurrentKernelThreadId()
{
#if __GLIBC__ == 2 && __GLIBC_MINOR__ < 30
    return static_cast<pid_t>(syscall(SYS_gettid));
#else
    return gettid();
#endif
}
#endif

class LoggerAccess {
public:
    LoggerAccess(std::string_view moduleName, ibmw_log_level_t lvl,
                 const std::vector<std::unique_ptr<LoggerDriverBase>>& loggerDriverVec)
        : module_name_(moduleName), lvl_(lvl), logger_driver_vec_(loggerDriverVec), base_(GenBase(this))
    {}

    ~LoggerAccess() = default;

    LoggerAccess(const LoggerAccess&) = delete;
    LoggerAccess& operator=(const LoggerAccess&) = delete;

    const ibmw_logger_base_t* NativeHandle() const { return &base_; }

    // Atomic to avoid data races when level is modified at runtime
    ibmw_log_level_t LogLevel() const { return lvl_.load(std::memory_order_relaxed); }
    void SetLogLevel(ibmw_log_level_t lvl) { lvl_.store(lvl, std::memory_order_relaxed); }

private:
    ibmw_log_level_t GetLogLevel() const { return lvl_.load(std::memory_order_relaxed); }

    void Log(ibmw_log_level_t lvl, uint32_t line, const char* fileName, const char* functionName, const char* logData,
             size_t logDataSize) const
    {
        // Note: MW_LOG macro already checks lvl >= GetLogLevel() before calling
        // this method, so this check is redundant on the macro path. We keep it
        // as a safety net for direct C-ABI callers (cost: one relaxed atomic load).
        // Levels from OFF up are not message levels; the drivers index per-level
        // tables with lvl, so they are dropped here (CORE-038).
        if (lvl >= lvl_.load(std::memory_order_relaxed) && static_cast<uint32_t>(lvl) < IBMW_LOG_LEVEL_OFF) {
#if defined(__GLIBC__) || defined(__OHOS__) // OHOS musl has gettid() too
            thread_local size_t tid(CurrentKernelThreadId());
#else
            thread_local size_t tid(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif

            LogDataWrapper logDataWrapper{.module_name = module_name_,
                                          .thread_id = tid,
                                          .t = std::chrono::system_clock::now(),
                                          .lvl = lvl,
                                          .line = line,
                                          .file_name = fileName,
                                          .function_name = functionName,
                                          .log_data = logData,
                                          .log_data_size = logDataSize};

            for (const auto& loggerDriverPtr : logger_driver_vec_) {
                loggerDriverPtr->Log(logDataWrapper);
            }
        }
    }

    static ibmw_logger_base_t GenBase(void* ctx)
    {
        return ibmw_logger_base_t{
            .struct_size = sizeof(ibmw_logger_base_t),
            .get_log_level = [](void* ctx) -> ibmw_log_level_t {
                return static_cast<LoggerAccess*>(ctx)->GetLogLevel();
            },
            .log =
                [](void* ctx, ibmw_log_level_t lvl, uint32_t line, const char* fileName, const char* functionName,
                   const char* logData, size_t logDataSize) {
                    static_cast<LoggerAccess*>(ctx)->Log(lvl, line, fileName, functionName, logData,
                                                         logDataSize); //
                },
            .ctx = ctx};
    }

private:
    const std::string module_name_;
    std::atomic<ibmw_log_level_t> lvl_;
    const std::vector<std::unique_ptr<LoggerDriverBase>>& logger_driver_vec_;

    const ibmw_logger_base_t base_;
};

} // namespace ibmw::runtime::core::logger
