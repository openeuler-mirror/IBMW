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

#include "c/logger/logger_base.h"
#include "base/log_util.h"

namespace ibmw::logger {

class LoggerRef {
public:
    LoggerRef() = default;
    explicit LoggerRef(const ibmw_logger_base_t* base_ptr) : base_ptr_(base_ptr) {}
    ~LoggerRef() = default;

    explicit operator bool() const { return (base_ptr_ != nullptr); }

    const ibmw_logger_base_t* NativeHandle() const { return base_ptr_; }

    uint32_t GetLogLevel() const
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        return static_cast<uint32_t>(base_ptr_->get_log_level(base_ptr_->ctx));
    }

    void Log(uint32_t lvl, uint32_t line, const char* file_name, const char* function_name, const char* log_data,
             size_t log_data_size) const
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        base_ptr_->log(base_ptr_->ctx, static_cast<ibmw_log_level_t>(lvl), line, file_name, function_name, log_data,
                       log_data_size);
    };

private:
    const ibmw_logger_base_t* base_ptr_ = nullptr;
};

inline LoggerRef GetSimpleLoggerRef()
{
    static constexpr ibmw_logger_base_t kSimpleLogger{
        .struct_size = sizeof(ibmw_logger_base_t),
        .get_log_level = [](void* ctx) -> ibmw_log_level_t {
            return static_cast<ibmw_log_level_t>(ibmw::common::util::SimpleLogger::GetLogLevel());
        },
        .log =
            [](void* ctx, ibmw_log_level_t lvl, uint32_t line, const char* file_name, const char* function_name,
               const char* log_data, size_t log_data_size) {
                ibmw::common::util::SimpleLogger::Log(static_cast<uint32_t>(lvl), line, file_name, function_name,
                                                      log_data, log_data_size); //
            }};

    return LoggerRef(&kSimpleLogger);
}

} // namespace ibmw::logger
