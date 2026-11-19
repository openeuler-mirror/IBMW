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

#include <utility>

#include "cpp/context/op_base.h"
#include "cpp/logger/logger.h"

namespace ibmw::context {

class OpLog : public OpBase {
public:
    using OpBase::OpBase;
    OpLog(Context& ctx, ibmw::common::util::SourceLocation loc) noexcept : OpBase(ctx, loc) {}

    template <class... Args>
    void Trace(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_TRACE, f, std::forward<Args>(a)...);
    }
    template <class... Args>
    void Debug(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_DEBUG, f, std::forward<Args>(a)...);
    }
    template <class... Args>
    void Info(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_INFO, f, std::forward<Args>(a)...);
    }
    template <class... Args>
    void Warn(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_WARN, f, std::forward<Args>(a)...);
    }
    template <class... Args>
    void Error(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_ERROR, f, std::forward<Args>(a)...);
    }
    template <class... Args>
    void Fatal(fmt::format_string<Args...> f, Args&&... a)
    {
        Log(IBMW_LOG_LEVEL_FATAL, f, std::forward<Args>(a)...);
    }

private:
    template <class... Args>
    void Log(std::uint32_t level, fmt::format_string<Args...> f, Args&&... args);
};

} // namespace ibmw::context
