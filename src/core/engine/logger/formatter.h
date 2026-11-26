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

#include <cassert>
#include <cinttypes>
#include <functional>

#include "engine/logger/logger_driver_base.h"
#include "engine/logger/log_level_tool.h"
#include "engine/logger/os.h"
#include "base/exception.h"
#include "base/time_util.h"

namespace ibmw::runtime::core::logger {

class LogFormatter {
public:
    std::string Format(const LogDataWrapper& logDataWrapper)
    {
        std::string buffer;
        buffer.reserve(logDataWrapper.log_data_size + estimated_size_); // reserve space for log data
        for (const auto& handler : format_handlers_) {
            handler(logDataWrapper, buffer);
        }
        return buffer;
    }

    void SetPattern(const std::string& pattern)
    {
        MW_ASSERT(!pattern.empty(), "Invalid argument: Logger's pattern cannot be empty");

        try {
            format_handlers_.clear();

            size_t pos = 0;
            size_t lastTextPos = 0;

            while (pos < pattern.length()) {
                if (pattern[pos] != '%' || pos + 1 >= pattern.length()) {
                    ++pos;
                    continue;
                }
                // deal with normal text
                if (pos > 0 && pattern[pos - 1] != '%') {
                    AddTextHandler(std::string_view(pattern.data() + lastTextPos, pos - lastTextPos));
                }

                // deal with format specifier
                AddSpecifierHandler(pattern[pos + 1]);
                pos += SPECIFIER_LENGTH;
                lastTextPos = pos;
            }

            // deal with the last text
            if (lastTextPos < pattern.length()) {
                AddTextHandler(std::string_view(pattern.data() + lastTextPos, pattern.length() - lastTextPos));
            }
        } catch (const std::exception& e) {
            throw ibmw::common::util::IbmwException("Error in LogFormatter::SetPattern: " + std::string(e.what()));
        }
    }

private:
    struct SpecifierHandler {
        char specifier;
        size_t estimated_width;
        void (*handler)(const LogDataWrapper&, std::string&);
    };

    void AddTextHandler(std::string_view text)
    {
        if (text.empty()) {
            return;
        }
        estimated_size_ += text.length();
        format_handlers_.emplace_back(
            [text = std::string(text)](const LogDataWrapper&, std::string& buffer) { buffer.append(text); });
    }

    void AddSpecifierHandler(char specifier)
    {
        static constexpr SpecifierHandler kHandlers[] = {
            {'c', DATE_TIME_WIDTH, FormatTime},             // data and time (2024-03-15 14:30:45)
            {'Y', YEAR_WIDTH, FormatYear},                  // year (2024)
            {'m', TWO_DIGIT_WIDTH, FormatMonth},            // month (03)
            {'d', TWO_DIGIT_WIDTH, FormatDay},              // day (15)
            {'H', TWO_DIGIT_WIDTH, FormatHour},             // hour (14)
            {'M', TWO_DIGIT_WIDTH, FormatMinute},           // minute (30)
            {'S', TWO_DIGIT_WIDTH, FormatSecond},           // second (45)
            {'D', DATE_WIDTH, FormatDate},                  // date only (2024-03-15)
            {'T', CLOCK_WIDTH, FormatClock},                // clock only (14:30:45)
            {'f', MICROSECONDS_WIDTH, FormatMicroseconds},  // microseconds (123456)
            {'A', WEEKDAY_MAX_WIDTH, FormatWeekday},        // weekay (Sunday)
            {'a', WEEKDAY_SHORT_WIDTH, FormatWeekdayShort}, // weekay-short (Sun)
            {'l', LEVEL_WIDTH, FormatLevel},                // log level (Info)
            {'t', THREAD_ID_WIDTH, FormatThreadId},         // thread id (1234)
            {'n', NAME_ESTIMATED_WIDTH, FormatModule},      // module name (test_module)
            {'G', NAME_ESTIMATED_WIDTH, FormatFileShort},   // file name_short (test_module.cpp)
            {'g', FILE_PATH_ESTIMATED_WIDTH, FormatFile},   // file name (/XX/YY/ZZ/test_module.cpp)
            {'R', LINE_NUMBER_WIDTH, FormatLine},           // row number (20)
            {'F', NAME_ESTIMATED_WIDTH, FormatFunction},    // function name (TestFunc)
            {'v', 0, FormatMessage},                        // message
        };
        for (const auto& entry : kHandlers) {
            if (entry.specifier == specifier) {
                estimated_size_ += entry.estimated_width;
                format_handlers_.emplace_back(entry.handler);
                return;
            }
        }
        format_handlers_.emplace_back(
            [c = specifier](const LogDataWrapper&, std::string& buffer) { buffer.push_back(c); });
    }

    // format time
    static void FormatTime(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetTimeStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    // format microseconds
    static void FormatMicroseconds(const LogDataWrapper& data, std::string& buffer)
    {
        constexpr int width = 6;

        char microStr[width];
        const uint64_t micros = ibmw::common::util::GetTimestampUs(data.t) % ibmw::common::util::kUsPerSecond;
        static_cast<void>(ibmw::common::util::WriteZeroPadded(microStr, static_cast<uint32_t>(micros), width));
        buffer.append(microStr, width);
    }

    static void FormatYear(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetYearStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatMonth(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetMonthStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatDay(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetDayStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatHour(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetHourStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatMinute(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetMinuteStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatSecond(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetSecondStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatDate(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetDateStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    static void FormatClock(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetClockStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    // format weekday
    static void FormatWeekday(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetWeekDayStr(std::chrono::system_clock::to_time_t(data.t)));
    }

    // format weekday-short
    static void FormatWeekdayShort(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(ibmw::common::util::GetWeekDayStrShort(std::chrono::system_clock::to_time_t(data.t)));
    }

    // format log level
    static void FormatLevel(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(LogLevelTool::GetLogLevelName(data.lvl));
    }

    // format message
    static void FormatMessage(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(data.log_data, data.log_data_size);
    }

    // format thread id
    static void FormatThreadId(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(std::to_string(data.thread_id));
    }

    // format module name
    static void FormatModule(const LogDataWrapper& data, std::string& buffer) { buffer.append(data.module_name); }

    // format file name
    static void FormatFile(const LogDataWrapper& data, std::string& buffer) { buffer.append(data.file_name); }

    // format file name (short)
    static void FormatFileShort(const LogDataWrapper& data, std::string& buffer)
    {
        if constexpr (sizeof(folder_seps) == 2) {
            // One separator (the default "/").
            const char* rv = std::strrchr(data.file_name, folder_seps[0]);
            const char* shortName = (rv != nullptr) ? rv + 1 : data.file_name;
            buffer.append(shortName);
        } else {
            // Several separators: FOLDER_SEPS was overridden.
            if (data.file_name == nullptr) [[unlikely]] {
                return;
            }

            std::string_view fileName(data.file_name);
            size_t pos = fileName.find_last_of(folder_seps);

            const char* shortName = (pos != std::string_view::npos) ? fileName.data() + pos + 1 : fileName.data();
            buffer.append(shortName);
        }
    }

    // format line number
    static void FormatLine(const LogDataWrapper& data, std::string& buffer)
    {
        buffer.append(std::to_string(data.line));
    }

    // format function name
    static void FormatFunction(const LogDataWrapper& data, std::string& buffer) { buffer.append(data.function_name); }

private:
    // Estimated output width of each format specifier, used to reserve the buffer.
    static constexpr size_t DATE_TIME_WIDTH = 19;
    static constexpr size_t YEAR_WIDTH = 4;
    static constexpr size_t TWO_DIGIT_WIDTH = 2;
    static constexpr size_t DATE_WIDTH = 10;
    static constexpr size_t CLOCK_WIDTH = 8;
    static constexpr size_t MICROSECONDS_WIDTH = 6;
    static constexpr size_t WEEKDAY_MAX_WIDTH = 9;
    static constexpr size_t WEEKDAY_SHORT_WIDTH = 3;
    static constexpr size_t LEVEL_WIDTH = 5;
    static constexpr size_t THREAD_ID_WIDTH = 10;
    static constexpr size_t NAME_ESTIMATED_WIDTH = 32;
    static constexpr size_t FILE_PATH_ESTIMATED_WIDTH = 256;
    static constexpr size_t LINE_NUMBER_WIDTH = 8;
    // A specifier is '%' followed by one character.
    static constexpr size_t SPECIFIER_LENGTH = 2;

    using FormatHandler = std::function<void(const LogDataWrapper&, std::string&)>;
    std::vector<FormatHandler> format_handlers_;

    size_t estimated_size_ = 0;
};

} // namespace ibmw::runtime::core::logger
