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

#include <chrono>
#include <concepts>
#include <ctime>
#include <string>
#include <string_view>

namespace ibmw::common::util {

template <typename Clock>
concept CompatibleClock = requires {
    typename Clock::time_point;
    { Clock::now() } -> std::same_as<typename Clock::time_point>;
};

enum TimeConstant {
    kSecondPerMinute = 60,
    kMinutePerHour = 60,
    kSecondPerHour = 3600,
    kHourPerDay = 24,
    kSecondPerDay = 86400,
    kMsPerSecond = 1000,
    kUsPerMs = 1000,
    kUsPerSecond = 1000000,
    kDayPerMonth = 30,
    kDayPerWeek = 7,
    kMonthPerYear = 12,
};

// struct tm counts years from 1900.
inline constexpr int TM_YEAR_BASE = 1900;
// Gregorian leap-year rule: every 4 years, except centuries not divisible by 400.
inline constexpr uint32_t LEAP_YEAR_INTERVAL = 4;
inline constexpr uint32_t YEARS_PER_CENTURY = 100;
inline constexpr uint32_t LEAP_CENTURY_INTERVAL = 400;
inline constexpr uint32_t LEAP_FEBRUARY_DAY_COUNT = 29;
// Widths of the printed date and clock fields.
inline constexpr size_t TIME_YEAR_DIGITS = 4;
inline constexpr size_t TIME_FIELD_DIGITS = 2;
inline constexpr uint32_t TIME_DECIMAL_BASE = 10;
inline constexpr size_t TIME_COMPACT_LENGTH = 15; // YYYYMMDD_hhmmss

/**
 * @brief Writes the last `width` decimal digits of value, zero padded, and returns the end of the written text
 */
inline char* WriteZeroPadded(char* out, uint32_t value, size_t width)
{
    for (size_t i = width; i > 0; --i) {
        out[i - 1] = static_cast<char>('0' + value % TIME_DECIMAL_BASE);
        value /= TIME_DECIMAL_BASE;
    }
    return out + width;
}

/**
 * @brief Converts a time point to nanoseconds since epoch
 */
template <typename Clock>
    requires CompatibleClock<Clock>
inline uint64_t GetTimestampNs(std::chrono::time_point<Clock> t)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline uint64_t GetCurTimestampNs()
{
    return GetTimestampNs(Clock::now());
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline const std::chrono::time_point<Clock> GetTimePointFromTimestampNs(uint64_t ns)
{
    return std::chrono::time_point<Clock>(
        std::chrono::duration_cast<typename std::chrono::time_point<Clock>::duration>(std::chrono::nanoseconds(ns)));
}

/**
 * @brief Converts a time point to microseconds since epoch
 */
template <typename Clock>
    requires CompatibleClock<Clock>
inline uint64_t GetTimestampUs(std::chrono::time_point<Clock> t)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count();
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline uint64_t GetCurTimestampUs()
{
    return GetTimestampUs(Clock::now());
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline const std::chrono::time_point<Clock> GetTimePointFromTimestampUs(uint64_t us)
{
    return std::chrono::time_point<Clock>(
        std::chrono::duration_cast<typename std::chrono::time_point<Clock>::duration>(std::chrono::microseconds(us)));
}

/**
 * @brief Converts a time point to milliseconds since epoch
 */
template <typename Clock>
    requires CompatibleClock<Clock>
inline uint64_t GetTimestampMs(std::chrono::time_point<Clock> t)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline uint64_t GetCurTimestampMs()
{
    return GetTimestampMs(Clock::now());
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline const std::chrono::time_point<Clock> GetTimePointFromTimestampMs(uint64_t ms)
{
    return std::chrono::time_point<Clock>(
        std::chrono::duration_cast<typename std::chrono::time_point<Clock>::duration>(std::chrono::milliseconds(ms)));
}

/**
 * @brief Converts a time point to seconds since epoch
 */
template <typename Clock>
    requires CompatibleClock<Clock>
inline uint64_t GetTimestampSec(std::chrono::time_point<Clock> t)
{
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline uint64_t GetCurTimestampSec()
{
    return GetTimestampSec(Clock::now());
}

template <typename Clock = std::chrono::system_clock>
    requires CompatibleClock<Clock>
inline const std::chrono::time_point<Clock> GetTimePointFromTimestampSec(uint64_t sec)
{
    return std::chrono::time_point<Clock>(
        std::chrono::duration_cast<typename std::chrono::time_point<Clock>::duration>(std::chrono::seconds(sec)));
}

inline time_t GetCurTimeT()
{
    return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
}

inline struct tm TimeT2TmLocal(time_t t)
{
    struct tm st {};
    if (localtime_r(&t, &st) == nullptr) {
        return tm{}; // t out of range: all fields zero instead of indeterminate
    }
    return st;
}

inline struct tm TimeT2TmGm(time_t t)
{
    struct tm st {};
    if (gmtime_r(&t, &st) == nullptr) {
        return tm{}; // t out of range: all fields zero instead of indeterminate
    }
    return st;
}

inline std::string_view GetTimeStr(tm t)
{
    thread_local char buf[20]; // 4+2+2+1+2+2+2+1
    char* p = WriteZeroPadded(buf, static_cast<uint32_t>(t.tm_year + TM_YEAR_BASE), TIME_YEAR_DIGITS);
    *p++ = '-';
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_mon + 1), TIME_FIELD_DIGITS);
    *p++ = '-';
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_mday), TIME_FIELD_DIGITS);
    *p++ = ' ';
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_hour), TIME_FIELD_DIGITS);
    *p++ = ':';
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_min), TIME_FIELD_DIGITS);
    *p++ = ':';
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_sec), TIME_FIELD_DIGITS);
    *p = '\0';
    return std::string_view(buf, static_cast<size_t>(p - buf));
}

/**
 * @brief Formats t as "YYYYMMDD_hhmmss", the form used in file names
 */
inline std::string GetCompactTimeStr(const tm& t)
{
    std::string out(TIME_COMPACT_LENGTH, '_');
    char* p = WriteZeroPadded(out.data(), static_cast<uint32_t>(t.tm_year + TM_YEAR_BASE), TIME_YEAR_DIGITS);
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_mon + 1), TIME_FIELD_DIGITS);
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_mday), TIME_FIELD_DIGITS);
    ++p; // '_'
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_hour), TIME_FIELD_DIGITS);
    p = WriteZeroPadded(p, static_cast<uint32_t>(t.tm_min), TIME_FIELD_DIGITS);
    static_cast<void>(WriteZeroPadded(p, static_cast<uint32_t>(t.tm_sec), TIME_FIELD_DIGITS));
    return out;
}

inline std::string_view GetTimeStr(time_t t)
{
    return GetTimeStr(TimeT2TmLocal(t));
}

inline struct tm GetCurTm()
{
    return TimeT2TmLocal(GetCurTimeT());
}

inline std::string_view GetCurTimeStr()
{
    return GetTimeStr(GetCurTimeT());
}

inline bool IsLeapYear(uint32_t year)
{
    return (year % YEARS_PER_CENTURY) ? (year % LEAP_YEAR_INTERVAL == 0) : (year % LEAP_CENTURY_INTERVAL == 0);
}

inline uint32_t GetMonthDayCount(uint32_t year, uint32_t month)
{
    static constexpr uint32_t kMonthDayCount[] = {
        31, // Jan
        28, // Feb
        31, // Mar
        30, // Apr
        31, // May
        30, // Jun
        31, // Jul
        31, // Aug
        30, // Sep
        31, // Oct
        30, // Nov
        31, // Dec
    };
    return (month == 1 && IsLeapYear(year)) ? LEAP_FEBRUARY_DAY_COUNT : kMonthDayCount[month];
}

inline int32_t GetLocalTimeZone()
{
    time_t now = GetCurTimeT();
    struct tm gt;
    struct tm lt;

    if (gmtime_r(&now, &gt) == nullptr || localtime_r(&now, &lt) == nullptr) {
        return 0; // cannot convert the current time: report UTC
    }

    time_t gmt = mktime(&gt);
    time_t lmt = mktime(&lt);

    return (int32_t)difftime(lmt, gmt);
}

inline bool IsPassDay(time_t lTime, time_t rTime, int32_t timeZone)
{
    time_t lDay = static_cast<time_t>((lTime + timeZone) / kSecondPerDay);
    time_t rDay = static_cast<time_t>((rTime + timeZone) / kSecondPerDay);
    return (lDay > rDay);
}

inline time_t GetDayStartTime(time_t t)
{
    struct tm st = TimeT2TmLocal(t);

    st.tm_sec = 0;
    st.tm_min = 0;
    st.tm_hour = 0;

    return mktime(&st);
}

inline uint32_t GetWeekDay(time_t t)
{
    struct tm st = TimeT2TmLocal(t);
    return (st.tm_wday) ? (st.tm_wday) : kDayPerWeek;
}

inline uint32_t GetWeekStartTime(time_t t)
{
    return static_cast<uint32_t>(GetDayStartTime(t - (GetWeekDay(t) - 1) * kSecondPerDay));
}

inline int32_t GetDayCount(time_t lTime, time_t rTime, int32_t timeZone)
{
    return static_cast<int32_t>((lTime + timeZone - rTime) / kSecondPerDay);
}

inline std::string_view GetWeekDayStr(time_t t)
{
    static constexpr std::string_view kWeekDays[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                                     "Thursday", "Friday", "Saturday"};
    struct tm st = TimeT2TmLocal(t);
    return kWeekDays[st.tm_wday];
}

inline std::string_view GetWeekDayStrShort(time_t t)
{
    static constexpr std::string_view kWeekDaysShort[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    struct tm st = TimeT2TmLocal(t);
    return kWeekDaysShort[st.tm_wday];
}

inline std::string_view GetYearStr(time_t t)
{
    thread_local char buf[5];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_year + TM_YEAR_BASE), TIME_YEAR_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetMonthStr(time_t t)
{
    thread_local char buf[3];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_mon + 1), TIME_FIELD_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetDayStr(time_t t)
{
    thread_local char buf[3];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_mday), TIME_FIELD_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetHourStr(time_t t)
{
    thread_local char buf[3];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_hour), TIME_FIELD_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetMinuteStr(time_t t)
{
    thread_local char buf[3];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_min), TIME_FIELD_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetSecondStr(time_t t)
{
    thread_local char buf[3];
    auto tm = TimeT2TmLocal(t);
    char* end = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_sec), TIME_FIELD_DIGITS);
    *end = '\0';
    return std::string_view(buf, static_cast<size_t>(end - buf));
}

inline std::string_view GetDateStr(time_t t)
{
    thread_local char buf[11];
    auto tm = TimeT2TmLocal(t);
    char* p = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_year + TM_YEAR_BASE), TIME_YEAR_DIGITS);
    *p++ = '-';
    p = WriteZeroPadded(p, static_cast<uint32_t>(tm.tm_mon + 1), TIME_FIELD_DIGITS);
    *p++ = '-';
    p = WriteZeroPadded(p, static_cast<uint32_t>(tm.tm_mday), TIME_FIELD_DIGITS);
    *p = '\0';
    return std::string_view(buf, static_cast<size_t>(p - buf));
}

inline std::string_view GetClockStr(time_t t)
{
    thread_local char buf[9];
    auto tm = TimeT2TmLocal(t);
    char* p = WriteZeroPadded(buf, static_cast<uint32_t>(tm.tm_hour), TIME_FIELD_DIGITS);
    *p++ = ':';
    p = WriteZeroPadded(p, static_cast<uint32_t>(tm.tm_min), TIME_FIELD_DIGITS);
    *p++ = ':';
    p = WriteZeroPadded(p, static_cast<uint32_t>(tm.tm_sec), TIME_FIELD_DIGITS);
    *p = '\0';
    return std::string_view(buf, static_cast<size_t>(p - buf));
}

} // namespace ibmw::common::util
