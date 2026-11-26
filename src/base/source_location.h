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

#include "base/ibmw_config.h"

#include <cstdint>

#if IBMW_HAS_STD_SOURCE_LOCATION
#include <source_location>
#endif

namespace ibmw::common::util {

#if IBMW_HAS_STD_SOURCE_LOCATION

using SourceLocation = std::source_location;

#else

class SourceLocation {
public:
    constexpr SourceLocation() noexcept = default;

#if defined(__GNUC__) || defined(__clang__)
    static constexpr SourceLocation current(const char* fileName = __builtin_FILE(),
                                            std::uint_least32_t line = __builtin_LINE(),
                                            const char* functionName = __builtin_FUNCTION()) noexcept
    {
        return SourceLocation(fileName, line, functionName);
    }
#else
    static constexpr SourceLocation current(const char* fileName = "unknown", std::uint_least32_t line = 0,
                                            const char* functionName = "unknown") noexcept
    {
        return SourceLocation(fileName, line, functionName);
    }
#endif

    [[nodiscard]] constexpr const char* file_name() const noexcept { return file_name_; }
    [[nodiscard]] constexpr std::uint_least32_t line() const noexcept { return line_; }
    [[nodiscard]] constexpr const char* function_name() const noexcept { return function_name_; }

private:
    constexpr SourceLocation(const char* fileName, std::uint_least32_t line, const char* functionName) noexcept
        : file_name_(fileName), line_(line), function_name_(functionName)
    {}

    const char* file_name_ = "unknown";
    std::uint_least32_t line_ = 0;
    const char* function_name_ = "unknown";
};

#endif

} // namespace ibmw::common::util
