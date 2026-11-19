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

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace ibmw::common::util {

/**
 * @brief trim string
 */
inline std::string& Trim(std::string& s)
{
    if (s.empty()) {
        return s;
    }
    s.erase(s.find_last_not_of(' ') + 1);
    s.erase(0, s.find_first_not_of(' '));
    return s;
}

inline std::string_view& Trim(std::string_view& s)
{
    if (s.empty()) {
        return s;
    }
    auto p = s.find_last_not_of(' ');
    s = s.substr(0, (p != std::string_view::npos) ? (p + 1) : 0);
    p = s.find_first_not_of(' ');
    s = s.substr((p != std::string_view::npos) ? p : s.size());
    return s;
}

/**
 * @brief parses a string like a=1&b=2&c=3 into map
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::map<StringType, StringType> SplitToMap(std::string_view source, std::string_view vsep = "&",
                                                   std::string_view msep = "=", bool trim = true, bool clear = true)
{
    std::map<StringType, StringType> result;

    if (source.empty() || vsep.empty() || msep.empty() || vsep == msep) {
        return result;
    }
    size_t v_pos_end = 0;
    size_t v_pos_start = 0;
    do {
        v_pos_end = source.find(vsep, v_pos_start);
        if (v_pos_end == std::string_view::npos) {
            v_pos_end = source.length();
        }
        if (v_pos_end > v_pos_start) {
            auto kv_str = source.substr(v_pos_start, v_pos_end - v_pos_start);
            size_t msep_pos = kv_str.find(msep);
            if (msep_pos != std::string_view::npos) {
                auto first = kv_str.substr(0, msep_pos);
                auto second = kv_str.substr(msep_pos + msep.size());
                if (trim) {
                    Trim(first);
                    if (!(clear && first.empty())) {
                        result[StringType(first)] = StringType(Trim(second));
                    }
                } else {
                    if (!(clear && first.empty())) {
                        result[StringType(first)] = StringType(second);
                    }
                }
            }
        }
        v_pos_start = v_pos_end + vsep.size();
    } while (v_pos_end < source.length());

    return result;
}

/**
 * @brief The string of the splicing map is a=1&b=2&c=3
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string JoinMap(const std::map<StringType, StringType>& kvmap, std::string_view vsep = "&",
                           std::string_view msep = "=")
{
    std::stringstream result;
    for (auto itr = kvmap.begin(); itr != kvmap.end(); ++itr) {
        if (itr != kvmap.begin()) {
            result << vsep;
        }
        result << itr->first << msep << itr->second;
    }
    return result.str();
}

/**
 * @brief Get val data in map with default value
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
// Returns by value: the default argument is a temporary that dies with the call.
inline StringType GetMapItemWithDef(const std::map<StringType, StringType>& m, const StringType& key,
                                    const StringType& defval = "")
{
    auto finditr = m.find(key);
    return (finditr != m.end()) ? (finditr->second) : defval;
}

/**
 * @brief Add kv field to s
 */
inline std::string& AddKV(std::string& s, std::string_view key, std::string_view val, std::string_view vsep = "&",
                          std::string_view msep = "=")
{
    if (!s.empty()) {
        s += vsep;
    }
    s += key;
    s += msep;
    s += val;
    return s;
}

/**
 * @brief Get the val corresponding to the key from a string like a=1&b=2&c=3
 */
inline std::string_view GetValueFromStrKV(std::string_view str, std::string_view key, std::string_view vsep = "&",
                                          std::string_view msep = "=", bool trim = true)
{
    if (key.empty() || vsep.empty() || msep.empty() || vsep == msep) {
        return "";
    }
    if (key.find(vsep) != std::string_view::npos || key.find(msep) != std::string_view::npos) {
        return "";
    }

    size_t key_pos = str.find(key);
    while (key_pos != std::string_view::npos) {
        size_t msep_pos = str.find(msep, key_pos + key.size());
        if (msep_pos == std::string_view::npos) {
            return "";
        }

        size_t key_start_pos = str.rfind(vsep, key_pos);
        if (key_start_pos == std::string_view::npos) {
            key_start_pos = 0;
        } else {
            key_start_pos += vsep.length();
        }

        bool right_key_flag = false;
        if (trim) {
            auto real_key = str.substr(key_start_pos, msep_pos - key_start_pos);
            Trim(real_key);
            if (real_key == key) {
                right_key_flag = true;
            }
        } else {
            if ((key_start_pos == key_pos) && (msep_pos == (key_pos + key.size()))) {
                right_key_flag = true;
            }
        }

        if (right_key_flag) {
            size_t val_start_pos = msep_pos + msep.size();
            size_t val_end_pos = str.find(vsep, val_start_pos);
            if (val_end_pos == std::string_view::npos) {
                val_end_pos = str.length();
            }

            if (trim) {
                auto re = str.substr(val_start_pos, val_end_pos - val_start_pos);
                return Trim(re);
            }
            return str.substr(val_start_pos, val_end_pos - val_start_pos);
        }

        key_pos = str.find(key, msep_pos + msep.length());
    }
    return "";
}

/**
 * @brief split string to vector
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::vector<StringType> SplitToVec(std::string_view source, std::string_view sep, bool trim = true,
                                          bool clear = true)
{
    std::vector<StringType> result;
    if (source.empty() || sep.empty()) {
        return result;
    }

    size_t pos_end = 0;
    size_t pos_start = 0;
    do {
        pos_end = source.find(sep, pos_start);
        if (pos_end == std::string_view::npos) {
            pos_end = source.length();
        }

        auto sub_str = source.substr(pos_start, pos_end - pos_start);

        if (trim) {
            Trim(sub_str);
        }

        if (!(clear && sub_str.empty())) {
            result.emplace_back(sub_str);
        }

        pos_start = pos_end + sep.size();
    } while (pos_end < source.length());

    return result;
}

/**
 * @brief splicing vector to string
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string JoinVec(const std::vector<StringType>& vec, std::string_view sep)
{
    std::string result;
    for (auto itr = vec.begin(); itr != vec.end(); ++itr) {
        if (itr != vec.begin()) {
            result += sep;
        }
        result += *itr;
    }
    return result;
}

/**
 * @brief splits the string to set, automatically deduplicates
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::set<StringType> SplitToSet(std::string_view source, std::string_view sep, bool trim = true,
                                       bool clear = true)
{
    std::set<StringType> result;
    if (source.empty() || sep.empty()) {
        return result;
    }

    size_t pos_end = 0;
    size_t pos_start = 0;
    do {
        pos_end = source.find(sep, pos_start);
        if (pos_end == std::string_view::npos) {
            pos_end = source.length();
        }

        auto sub_str = source.substr(pos_start, pos_end - pos_start);

        if (trim) {
            Trim(sub_str);
        }

        if (!(clear && sub_str.empty())) {
            result.emplace(sub_str);
        }

        pos_start = pos_end + sep.size();
    } while (pos_end < source.length());

    return result;
}

/**
 * @brief splicing set to string
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string JoinSet(const std::set<StringType>& st, std::string_view sep)
{
    std::string result;
    for (auto itr = st.begin(); itr != st.end(); ++itr) {
        if (itr != st.begin()) {
            result += sep;
        }
        result += *itr;
    }
    return result;
}

/**
 * @brief determines whether the key string is in the list string
 */
inline bool CheckIfInList(std::string_view str, std::string_view key, std::string_view sep = ",", bool trim = true)
{
    if (key.empty() || sep.empty()) {
        return false;
    }
    if (key.find(sep) != std::string_view::npos) {
        return false;
    }

    size_t key_pos = str.find(key);
    while (key_pos != std::string_view::npos) {
        size_t key_start_pos = str.rfind(sep, key_pos);
        if (key_start_pos == std::string_view::npos) {
            key_start_pos = 0;
        } else {
            key_start_pos += sep.length();
        }

        size_t key_end_pos = str.find(sep, key_pos + key.length());
        if (key_end_pos == std::string_view::npos) {
            key_end_pos = str.length();
        }

        if (trim) {
            auto real_key = str.substr(key_start_pos, key_end_pos - key_start_pos);
            Trim(real_key);
            if (real_key == key) {
                return true;
            }
        } else {
            if ((key_start_pos == key_pos) && (key_end_pos == (key_pos + key.size()))) {
                return true;
            }
        }

        key_pos = str.find(key, key_end_pos + sep.length());
    }

    return false;
}

/**
 * @brief comparison version, such as 6.1.1 6.2.8
 */
inline int CmpVersion(std::string_view ver1, std::string_view ver2)
{
    const auto& version1_detail = SplitToVec<std::string_view>(ver1, ".", true, true);
    const auto& version2_detail = SplitToVec<std::string_view>(ver2, ".", true, true);

    size_t idx = 0;
    for (idx = 0; idx < version1_detail.size() && idx < version2_detail.size(); ++idx) {
        int ver1_num = 0;
        int ver2_num = 0;
        auto [ptr1, ec1] = std::from_chars(version1_detail[idx].data(),
                                           version1_detail[idx].data() + version1_detail[idx].size(), ver1_num);
        auto [ptr2, ec2] = std::from_chars(version2_detail[idx].data(),
                                           version2_detail[idx].data() + version2_detail[idx].size(), ver2_num);
        if (ec1 != std::errc() || ec2 != std::errc() ||
            ptr1 != version1_detail[idx].data() + version1_detail[idx].size() ||
            ptr2 != version2_detail[idx].data() + version2_detail[idx].size()) {
            throw std::runtime_error("Invalid version format");
        }
        if (ver1_num < ver2_num) {
            return -1;
        }
        if (ver1_num > ver2_num) {
            return 1;
        }
    }
    if (idx == version1_detail.size() && idx == version2_detail.size()) {
        return 0;
    }
    return version1_detail.size() > version2_detail.size() ? 1 : -1;
}

/**
 * @brief Check whether the version is between the set versions
 */
inline bool CheckVersionInside(std::string_view ver, std::string_view start_ver, std::string_view end_ver)
{
    return (CmpVersion(ver, start_ver.empty() ? "0.0.0.0" : start_ver) >= 0 &&
            CmpVersion(ver, end_ver.empty() ? "999.9.9.9" : end_ver) <= 0);
}

/**
 * @brief Change the specified string ov in a string to the string nv
 */
inline std::string& ReplaceString(std::string& str, std::string_view ov, std::string_view nv)
{
    if (str.empty() || ov.empty()) {
        return str;
    }
    std::vector<size_t> vec_pos;
    size_t pos = 0;
    size_t old_len = ov.size();
    size_t new_len = nv.size();
    while ((pos = str.find(ov, pos)) != std::string::npos) {
        vec_pos.emplace_back(pos);
        pos += old_len;
    }
    const size_t vec_len = vec_pos.size();
    if (vec_len) {
        if (old_len == new_len) {
            for (size_t ii = 0; ii < vec_len; ++ii) {
                memcpy(str.data() + vec_pos[ii], nv.data(), new_len);
            }
        } else if (old_len > new_len) {
            char* p = str.data() + vec_pos[0];
            vec_pos.emplace_back(str.size());
            for (size_t ii = 0; ii < vec_len; ++ii) {
                memcpy(p, nv.data(), new_len);
                p += new_len;
                size_t cplen = vec_pos[ii + 1] - vec_pos[ii] - old_len;
                memmove(p, str.data() + vec_pos[ii] + old_len, cplen);
                p += cplen;
            }
            str.resize(static_cast<size_t>(p - str.data()));
        } else {
            size_t diff = new_len - old_len;
            vec_pos.emplace_back(str.size());
            str.resize(str.size() + diff * vec_len);
            char* p = str.data() + str.size();
            for (size_t ii = vec_len - 1; ii < vec_len; --ii) {
                size_t cplen = vec_pos[ii + 1] - vec_pos[ii] - old_len;
                p -= cplen;
                memmove(p, str.data() + vec_pos[ii] + old_len, cplen);
                p -= new_len;
                memcpy(p, nv.data(), new_len);
            }
        }
    }
    return str;
}

/**
 * @brief determines whether a string is composed of numbers and letters
 */
inline bool IsAlnumStr(std::string_view str)
{
    if (str.length() == 0) {
        return false;
    }
    for (const auto& c : str) {
        if (!isalnum(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

/**
 * @brief determines whether the string is composed of numbers
 */
inline bool IsDigitStr(std::string_view str)
{
    if (str.length() == 0) {
        return false;
    }
    for (const auto& c : str) {
        if (c > '9' || c < '0') {
            return false;
        }
    }
    return true;
}

/**
 * @brief Get the collection of keys in map
 */
template <typename KeyType, typename ValType>
inline std::set<KeyType> GetMapKeys(const std::map<KeyType, ValType>& m)
{
    std::set<KeyType> re;
    for (const auto& it : m) {
        re.emplace(it.first);
    }
    return re;
}

/**
 * @brief Draw a table
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string DrawTable(const std::vector<std::vector<StringType>>& table, bool with_header = true)
{
    size_t num_logical_rows = table.size();
    if (num_logical_rows == 0) {
        return "<empty table>";
    }

    auto split_lines = [](std::string_view sv) {
        std::vector<std::string_view> result;
        size_t start = 0;
        for (size_t i = 0; i < sv.size(); ++i) {
            if (sv[i] == '\n') {
                size_t end = i;
                if (end > start && sv[end - 1] == '\r') {
                    end--;
                }
                result.push_back(sv.substr(start, end - start));
                start = i + 1;
            }
        }
        size_t end = sv.size();
        if (end > start && (sv[end - 1] == '\r' || sv[end - 1] == '\n')) {
            end--;
        }
        result.push_back(sv.substr(start, end - start));
        return result;
    };

    std::vector<size_t> column_width;

    for (const auto& row_item : table) {
        if (column_width.size() < row_item.size()) {
            column_width.resize(row_item.size(), 0);
        }
        for (size_t ii = 0; ii < row_item.size(); ++ii) {
            std::vector<std::string_view> lines = split_lines(row_item[ii]);
            size_t max_line_width_in_cell = 0;
            for (const auto& line : lines) {
                max_line_width_in_cell = std::max(max_line_width_in_cell, line.size());
            }

            column_width[ii] = std::max(column_width[ii], max_line_width_in_cell);
        }
    }

    if (column_width.empty() && num_logical_rows > 0) {
        return "<table with rows but no columns>";
    }

    for (auto& item : column_width) {
        item += 2;
    }

    size_t num_columns = column_width.size();
    std::stringstream result;

    auto draw_horizontal_line = [&]() {
        for (size_t jj = 0; jj < num_columns; ++jj) {
            result << "+" << std::setfill('-') << std::setw(column_width[jj]) << "-";
        }
        result << "+\n";
    };

    // first line
    draw_horizontal_line();

    for (size_t ii = 0; ii < num_logical_rows; ++ii) {
        size_t max_visual_lines_this_row = 1;
        std::vector<std::vector<std::string_view>> split_cells_this_row(num_columns);

        for (size_t jj = 0; jj < num_columns; ++jj) {
            if (table[ii].size() > jj) {
                split_cells_this_row[jj] = split_lines(table[ii][jj]);
                max_visual_lines_this_row = std::max(max_visual_lines_this_row, split_cells_this_row[jj].size());
            } else {
                split_cells_this_row[jj].push_back({});
            }
        }

        for (size_t line_idx = 0; line_idx < max_visual_lines_this_row; ++line_idx) {
            for (size_t jj = 0; jj < num_columns; ++jj) {
                std::string_view current_line_content = (line_idx < (size_t)split_cells_this_row[jj].size())
                                                            ? split_cells_this_row[jj][line_idx]
                                                            : std::string_view{};

                std::string cell_output = " ";
                cell_output += current_line_content;

                result << "|" << std::left << std::setfill(' ') << std::setw(column_width[jj]) << cell_output;
            }
            result << "|\n";
        }
        // table header
        if (with_header && ii == 0) {
            draw_horizontal_line();
        }
    }

    // last line
    draw_horizontal_line();

    return result.str();
}

/**
 * @brief Render tabular data as an indented tree (no ASCII boxes).
 *
 * For a "key-value" table (2 columns, no header row, e.g. Base Info):
 *     key1 : val1
 *     key2 : val2
 *
 * For a multi-column table with a header row:
 *     - col0=val0  col1=val1  col2=val2
 *     - col0=val0  col1=val1  col2=val2
 *
 * @param table   2D string table. First row is the header when @p with_header is true.
 * @param with_header  If true, treat row 0 as column names.
 * @param indent  Prefix string for each line (default: 4 spaces).
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string FormatTree(const std::vector<std::vector<StringType>>& table, bool with_header = true,
                              std::string_view indent = "  ")
{
    if (table.empty()) {
        return std::string(indent) + "(none)\n";
    }

    std::ostringstream out;

    // Key-value mode: 2 columns, no header
    if (!with_header && !table.empty() && table[0].size() == 2) {
        size_t max_key = 0;
        for (const auto& row : table) {
            if (!row.empty()) {
                max_key = std::max(max_key, std::string_view(row[0]).size());
            }
        }
        for (const auto& row : table) {
            if (row.size() >= 2) {
                out << indent << std::left << std::setw(static_cast<int>(max_key + 2)) << std::string(row[0]) + ": "
                    << row[1] << "\n";
            }
        }
        return out.str();
    }

    // General table mode: compute column widths, render aligned columns
    size_t header_count = with_header ? 1 : 0;
    size_t data_start = header_count;

    std::vector<std::string_view> headers;
    if (with_header && !table.empty()) {
        for (const auto& h : table[0]) {
            headers.emplace_back(h);
        }
    }

    if (table.size() <= data_start) {
        out << indent << "(none)\n";
        return out.str();
    }

    // Compute max width per column (across header + data)
    size_t num_cols = 0;
    for (const auto& row : table) {
        num_cols = std::max(num_cols, row.size());
    }
    std::vector<size_t> col_widths(num_cols, 0);
    for (const auto& row : table) {
        for (size_t j = 0; j < row.size(); ++j) {
            // For multiline cells, use the longest line
            std::string_view cell(row[j]);
            size_t max_line = 0;
            size_t pos = 0;
            while (pos < cell.size()) {
                auto nl = cell.find('\n', pos);
                size_t len = (nl == std::string_view::npos) ? cell.size() - pos : nl - pos;
                max_line = std::max(max_line, len);
                pos += len + 1;
            }
            col_widths[j] = std::max(col_widths[j], max_line);
        }
    }

    // Print header
    if (with_header) {
        out << indent;
        for (size_t j = 0; j < headers.size(); ++j) {
            out << std::left << std::setw(static_cast<int>(col_widths[j] + 2)) << headers[j];
        }
        out << "\n" << indent;
        for (size_t j = 0; j < headers.size(); ++j) {
            out << std::string(col_widths[j], '-');
            if (j + 1 < headers.size()) {
                out << "  ";
            }
        }
        out << "\n";
    }

    // Print data rows
    for (size_t i = data_start; i < table.size(); ++i) {
        const auto& row = table[i];
        out << indent;
        for (size_t j = 0; j < row.size(); ++j) {
            out << std::left << std::setw(static_cast<int>(col_widths[j] + 2)) << row[j];
        }
        out << "\n";
    }

    return out.str();
}

/**
 * @brief Replace the part of the string in the form of ${XXX_ENV} with the value of the corresponding environment
 * variable
 */
inline std::string ReplaceEnvVars(std::string_view input)
{
    // A linear scan instead of a std::regex built on every call (API-040).
    // Same rules as before: the name is everything up to the first '}', must
    // be non-empty, and inserted values are not expanded again.
    std::string result(input);
    size_t cur_pos = 0;
    while ((cur_pos = result.find("${", cur_pos)) != std::string::npos) {
        const size_t close = result.find('}', cur_pos + 2);
        if (close == std::string::npos) {
            break;
        }
        if (close == cur_pos + 2) { // "${}" is kept literally
            ++cur_pos;
            continue;
        }
        const std::string env_name = result.substr(cur_pos + 2, close - cur_pos - 2);
        const char* env_val = std::getenv(env_name.c_str());
        if (env_val == nullptr) {
            env_val = "";
        }
        result.replace(cur_pos, close + 1 - cur_pos, env_val);
        cur_pos += strlen(env_val);
    }
    return result;
}

// The <cctype> functions need the value as unsigned char: a UTF-8 byte is a
// negative char, which is undefined behavior for them.
inline char CharToLower(char c)
{
    return static_cast<char>(tolower(static_cast<unsigned char>(c)));
}
inline char CharToUpper(char c)
{
    return static_cast<char>(toupper(static_cast<unsigned char>(c)));
}

inline std::string& StrToLower(std::string& str)
{
    std::transform(str.begin(), str.end(), str.begin(), CharToLower);
    return str;
}

inline std::string StrToLower(std::string_view str)
{
    std::string result;
    result.resize(str.size());
    std::transform(str.begin(), str.end(), result.begin(), CharToLower);
    return result;
}

inline std::string& StrToUpper(std::string& str)
{
    std::transform(str.begin(), str.end(), str.begin(), CharToUpper);
    return str;
}

inline std::string StrToUpper(std::string_view str)
{
    std::string result;
    result.resize(str.size());
    std::transform(str.begin(), str.end(), result.begin(), CharToUpper);
    return result;
}

inline bool CheckIEqual(std::string_view str1, std::string_view str2)
{
    if (str1.size() != str2.size()) {
        return false;
    }
    return std::equal(str1.begin(), str1.end(), str2.begin(),
                      [](char a, char b) { return CharToLower(a) == CharToLower(b); });
}

inline std::string& StrToTitleCase(std::string& str)
{
    if (str.empty()) {
        return str;
    }
    std::string::iterator it = str.begin();
    *it = CharToUpper(*it);
    for (; it != str.end() - 1; ++it) {
        if (*it == ' ') {
            *(it + 1) = CharToUpper(*(it + 1));
        }
    }
    return str;
}

inline std::string& StandardisePath(std::string& path)
{
    if (path.empty()) {
        return (path = "/");
    }
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path[path.length() - 1] != '/') {
        path += '/';
    }
    return path;
}

inline bool StartsWith(std::string_view str, std::string_view pattern, bool ignore_case = false)
{
    const size_t str_len = str.length();
    const size_t pattern_len = pattern.length();
    if (str_len < pattern_len || pattern_len == 0) {
        return false;
    }

    if (ignore_case) {
        for (size_t i = 0; i < pattern_len; ++i) {
            if (CharToLower(pattern[i]) != CharToLower(str[i])) {
                return false;
            }
        }
        return true;
    }
    for (size_t i = 0; i < pattern_len; ++i) {
        if (pattern[i] != str[i]) {
            return false;
        }
    }
    return true;
}

inline bool EndsWith(std::string_view str, std::string_view pattern, bool ignore_case = false)
{
    const size_t str_len = str.length();
    const size_t pattern_len = pattern.length();
    if (str_len < pattern_len || pattern_len == 0) {
        return false;
    }

    const size_t& begin_pos = str_len - pattern_len;
    if (ignore_case) {
        for (size_t i = 0; i < pattern_len; ++i) {
            if (CharToLower(pattern[i]) != CharToLower(str[begin_pos + i])) {
                return false;
            }
        }
        return true;
    }
    for (size_t i = 0; i < pattern_len; i++) {
        if (pattern[i] != str[begin_pos + i]) {
            return false;
        }
    }
    return true;
}

/**
 * @brief fnv1a hash algorithm, 64 bits
 */
inline uint64_t Hash64Fnv1a(const char* data, size_t len)
{
    constexpr uint64_t kPrime = 0x100000001b3;
    uint64_t hash = 0xcbf29ce484222325;
    for (size_t i = 0; i < len; ++i) {
        hash = (hash ^ static_cast<uint8_t>(data[i])) * kPrime;
    }
    return hash;
}

/**
 * @brief fnv1a hash algorithm, 32 bits
 */
inline uint32_t Hash32Fnv1a(const char* data, size_t len)
{
    constexpr uint32_t kPrime = 0x1000193;
    uint32_t hash = 0x811c9dc5;
    for (size_t i = 0; i < len; ++i) {
        hash = (hash ^ static_cast<uint8_t>(data[i])) * kPrime;
    }
    return hash;
}

template <typename T>
inline std::string SSToString(const T& obj)
{
    std::stringstream ss;
    ss << obj;
    return ss.str();
}

struct StringHash {
    using hash_type = std::hash<std::string_view>;
    using is_transparent = void;

    std::size_t operator()(const char* str) const { return hash_type{}(str); }
    std::size_t operator()(std::string_view str) const { return hash_type{}(str); }
    std::size_t operator()(std::string const& str) const { return hash_type{}(str); }
};

/**
 * @brief Safely calculates truncation position for UTF-8 string
 */
inline size_t SafeUtf8TruncationLength(const char* utf8_str, size_t actual_length, size_t desired_length) noexcept
{
    if (desired_length >= actual_length) {
        return actual_length;
    }

    size_t truncate_pos = desired_length;
    constexpr uint8_t CONT_BYTE_MASK = 0xC0;
    constexpr uint8_t CONT_BYTE_FLAG = 0x80;

    if ((utf8_str[truncate_pos] & CONT_BYTE_MASK) != CONT_BYTE_FLAG) {
        return truncate_pos;
    }

    while (truncate_pos > 0 && ((utf8_str[truncate_pos] & CONT_BYTE_MASK) == CONT_BYTE_FLAG)) {
        --truncate_pos;
    }

    return truncate_pos;
}

} // namespace ibmw::common::util
