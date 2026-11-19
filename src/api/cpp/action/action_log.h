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

// Diagnostics sink of the public DDS-only action layers. These layers run
// without a framework logger, so they write to stdout/stderr by default;
// SetActionLogSink() lets the application redirect or silence the output.
//
// The sink is a header-local inline variable: with hidden symbol visibility
// every shared object that includes this header has its own copy, so call
// SetActionLogSink() from each shared object that uses the action layers.

#ifndef IBMW_API_CPP_ACTION_ACTION_LOG_H_
#define IBMW_API_CPP_ACTION_ACTION_LOG_H_

#include <atomic>
#include <iostream>
#include <string>
#include <string_view>

namespace ibmw::action {

enum class ActionLogLevel { kInfo, kWarn, kError };

// Called from DDS listener and worker threads, so it must be thread safe.
using ActionLogSink = void (*)(ActionLogLevel level, std::string_view message) noexcept;

namespace detail {

inline std::atomic<ActionLogSink> g_action_log_sink{nullptr};

inline void WriteActionLogToStdStreams(ActionLogLevel level, std::string_view message)
{
    const std::string_view tag = level == ActionLogLevel::kInfo   ? "[INFO] "
                                 : level == ActionLogLevel::kWarn ? "[WARN] "
                                                                  : "[ERROR] ";
    std::string line;
    line.reserve(tag.size() + message.size() + 1);
    line.append(tag).append(message).push_back('\n');
    auto& stream = level == ActionLogLevel::kInfo ? std::cout : std::cerr;
    stream << line << std::flush;
}

} // namespace detail

// Passing nullptr restores the default stdout/stderr output.
inline void SetActionLogSink(ActionLogSink sink) noexcept
{
    detail::g_action_log_sink.store(sink, std::memory_order_release);
}

// Never throws: it is called from DDS listener threads.
inline void ActionLog(ActionLogLevel level, std::string_view message) noexcept
{
    if (const auto sink = detail::g_action_log_sink.load(std::memory_order_acquire)) {
        sink(level, message);
        return;
    }
    try {
        detail::WriteActionLogToStdStreams(level, message);
    } catch (...) {
        // A diagnostic that cannot be written is dropped.
    }
}

} // namespace ibmw::action

#endif // IBMW_API_CPP_ACTION_ACTION_LOG_H_
