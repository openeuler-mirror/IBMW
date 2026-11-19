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
    size_t vPosEnd = 0;
    size_t vPosStart = 0;
    do {
        vPosEnd = source.find(vsep, vPosStart);
        if (vPosEnd == std::string_view::npos) {
            vPosEnd = source.length();
        }
        if (vPosEnd > vPosStart) {
            auto kvStr = source.substr(vPosStart, vPosEnd - vPosStart);
            size_t msepPos = kvStr.find(msep);
            if (msepPos != std::string_view::npos) {
                auto first = kvStr.substr(0, msepPos);
                auto second = kvStr.substr(msepPos + msep.size());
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
        vPosStart = vPosEnd + vsep.size();
    } while (vPosEnd < source.length());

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

    size_t keyPos = str.find(key);
    while (keyPos != std::string_view::npos) {
        size_t msepPos = str.find(msep, keyPos + key.size());
        if (msepPos == std::string_view::npos) {
            return "";
        }

        size_t keyStartPos = str.rfind(vsep, keyPos);
        if (keyStartPos == std::string_view::npos) {
            keyStartPos = 0;
        } else {
            keyStartPos += vsep.length();
        }

        bool rightKeyFlag = false;
        if (trim) {
            auto realKey = str.substr(keyStartPos, msepPos - keyStartPos);
            Trim(realKey);
            if (realKey == key) {
                rightKeyFlag = true;
            }
        } else {
            if ((keyStartPos == keyPos) && (msepPos == (keyPos + key.size()))) {
                rightKeyFlag = true;
            }
        }

        if (rightKeyFlag) {
            size_t valStartPos = msepPos + msep.size();
            size_t valEndPos = str.find(vsep, valStartPos);
            if (valEndPos == std::string_view::npos) {
                valEndPos = str.length();
            }

            if (trim) {
                auto re = str.substr(valStartPos, valEndPos - valStartPos);
                return Trim(re);
            }
            return str.substr(valStartPos, valEndPos - valStartPos);
        }

        keyPos = str.find(key, msepPos + msep.length());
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

    size_t posEnd = 0;
    size_t posStart = 0;
    do {
        posEnd = source.find(sep, posStart);
        if (posEnd == std::string_view::npos) {
            posEnd = source.length();
        }

        auto subStr = source.substr(posStart, posEnd - posStart);

        if (trim) {
            Trim(subStr);
        }

        if (!(clear && subStr.empty())) {
            result.emplace_back(subStr);
        }

        posStart = posEnd + sep.size();
    } while (posEnd < source.length());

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

    size_t posEnd = 0;
    size_t posStart = 0;
    do {
        posEnd = source.find(sep, posStart);
        if (posEnd == std::string_view::npos) {
            posEnd = source.length();
        }

        auto subStr = source.substr(posStart, posEnd - posStart);

        if (trim) {
            Trim(subStr);
        }

        if (!(clear && subStr.empty())) {
            result.emplace(subStr);
        }

        posStart = posEnd + sep.size();
    } while (posEnd < source.length());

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

    size_t keyPos = str.find(key);
    while (keyPos != std::string_view::npos) {
        size_t keyStartPos = str.rfind(sep, keyPos);
        if (keyStartPos == std::string_view::npos) {
            keyStartPos = 0;
        } else {
            keyStartPos += sep.length();
        }

        size_t keyEndPos = str.find(sep, keyPos + key.length());
        if (keyEndPos == std::string_view::npos) {
            keyEndPos = str.length();
        }

        if (trim) {
            auto realKey = str.substr(keyStartPos, keyEndPos - keyStartPos);
            Trim(realKey);
            if (realKey == key) {
                return true;
            }
        } else {
            if ((keyStartPos == keyPos) && (keyEndPos == (keyPos + key.size()))) {
                return true;
            }
        }

        keyPos = str.find(key, keyEndPos + sep.length());
    }

    return false;
}

/**
 * @brief comparison version, such as 6.1.1 6.2.8
 */
inline int CmpVersion(std::string_view ver1, std::string_view ver2)
{
    const auto& version1Detail = SplitToVec<std::string_view>(ver1, ".", true, true);
    const auto& version2Detail = SplitToVec<std::string_view>(ver2, ".", true, true);

    size_t idx = 0;
    for (idx = 0; idx < version1Detail.size() && idx < version2Detail.size(); ++idx) {
        int ver1Num = 0;
        int ver2Num = 0;
        auto [ptr1, ec1] = std::from_chars(version1Detail[idx].data(),
                                           version1Detail[idx].data() + version1Detail[idx].size(), ver1Num);
        auto [ptr2, ec2] = std::from_chars(version2Detail[idx].data(),
                                           version2Detail[idx].data() + version2Detail[idx].size(), ver2Num);
        if (ec1 != std::errc() || ec2 != std::errc() ||
            ptr1 != version1Detail[idx].data() + version1Detail[idx].size() ||
            ptr2 != version2Detail[idx].data() + version2Detail[idx].size()) {
            throw std::runtime_error("Invalid version format");
        }
        if (ver1Num < ver2Num) {
            return -1;
        }
        if (ver1Num > ver2Num) {
            return 1;
        }
    }
    if (idx == version1Detail.size() && idx == version2Detail.size()) {
        return 0;
    }
    return version1Detail.size() > version2Detail.size() ? 1 : -1;
}

/**
 * @brief Check whether the version is between the set versions
 */
inline bool CheckVersionInside(std::string_view ver, std::string_view startVer, std::string_view endVer)
{
    return (CmpVersion(ver, startVer.empty() ? "0.0.0.0" : startVer) >= 0 &&
            CmpVersion(ver, endVer.empty() ? "999.9.9.9" : endVer) <= 0);
}

/**
 * @brief Change the specified string ov in a string to the string nv
 */
inline std::string& ReplaceString(std::string& str, std::string_view ov, std::string_view nv)
{
    if (str.empty() || ov.empty()) {
        return str;
    }
    std::vector<size_t> vecPos;
    size_t pos = 0;
    size_t oldLen = ov.size();
    size_t newLen = nv.size();
    while ((pos = str.find(ov, pos)) != std::string::npos) {
        vecPos.emplace_back(pos);
        pos += oldLen;
    }
    const size_t vecLen = vecPos.size();
    if (vecLen) {
        if (oldLen == newLen) {
            for (size_t ii = 0; ii < vecLen; ++ii) {
                std::copy_n(nv.data(), newLen, str.data() + vecPos[ii]);
            }
        } else if (oldLen > newLen) {
            char* p = str.data() + vecPos[0];
            vecPos.emplace_back(str.size());
            for (size_t ii = 0; ii < vecLen; ++ii) {
                std::copy_n(nv.data(), newLen, p);
                p += newLen;
                size_t cplen = vecPos[ii + 1] - vecPos[ii] - oldLen;
                // Shift left: the destination starts before the source, so a forward copy is safe.
                std::copy_n(str.data() + vecPos[ii] + oldLen, cplen, p);
                p += cplen;
            }
            str.resize(static_cast<size_t>(p - str.data()));
        } else {
            size_t diff = newLen - oldLen;
            vecPos.emplace_back(str.size());
            str.resize(str.size() + diff * vecLen);
            char* p = str.data() + str.size();
            for (size_t ii = vecLen - 1; ii < vecLen; --ii) {
                size_t cplen = vecPos[ii + 1] - vecPos[ii] - oldLen;
                p -= cplen;
                const char* src = str.data() + vecPos[ii] + oldLen;
                // Shift right: the destination ends after the source, so copy backwards.
                std::copy_backward(src, src + cplen, p + cplen);
                p -= newLen;
                std::copy_n(nv.data(), newLen, p);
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
inline std::string DrawTable(const std::vector<std::vector<StringType>>& table, bool withHeader = true)
{
    size_t numLogicalRows = table.size();
    if (numLogicalRows == 0) {
        return "<empty table>";
    }

    auto splitLines = [](std::string_view sv) {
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

    std::vector<size_t> columnWidth;

    for (const auto& rowItem : table) {
        if (columnWidth.size() < rowItem.size()) {
            columnWidth.resize(rowItem.size(), 0);
        }
        for (size_t ii = 0; ii < rowItem.size(); ++ii) {
            std::vector<std::string_view> lines = splitLines(rowItem[ii]);
            size_t maxLineWidthInCell = 0;
            for (const auto& line : lines) {
                maxLineWidthInCell = std::max(maxLineWidthInCell, line.size());
            }

            columnWidth[ii] = std::max(columnWidth[ii], maxLineWidthInCell);
        }
    }

    if (columnWidth.empty() && numLogicalRows > 0) {
        return "<table with rows but no columns>";
    }

    for (auto& item : columnWidth) {
        item += 2;
    }

    size_t numColumns = columnWidth.size();
    std::stringstream result;

    auto drawHorizontalLine = [&numColumns, &result, &columnWidth]() {
        for (size_t jj = 0; jj < numColumns; ++jj) {
            result << "+" << std::setfill('-') << std::setw(columnWidth[jj]) << "-";
        }
        result << "+\n";
    };

    // first line
    drawHorizontalLine();

    for (size_t ii = 0; ii < numLogicalRows; ++ii) {
        size_t maxVisualLinesThisRow = 1;
        std::vector<std::vector<std::string_view>> splitCellsThisRow(numColumns);

        for (size_t jj = 0; jj < numColumns; ++jj) {
            if (table[ii].size() > jj) {
                splitCellsThisRow[jj] = splitLines(table[ii][jj]);
                maxVisualLinesThisRow = std::max(maxVisualLinesThisRow, splitCellsThisRow[jj].size());
            } else {
                splitCellsThisRow[jj].push_back({});
            }
        }

        for (size_t lineIdx = 0; lineIdx < maxVisualLinesThisRow; ++lineIdx) {
            for (size_t jj = 0; jj < numColumns; ++jj) {
                std::string_view currentLineContent = (lineIdx < (size_t)splitCellsThisRow[jj].size())
                                                          ? splitCellsThisRow[jj][lineIdx]
                                                          : std::string_view{};

                std::string cellOutput = " ";
                cellOutput += currentLineContent;

                result << "|" << std::left << std::setfill(' ') << std::setw(columnWidth[jj]) << cellOutput;
            }
            result << "|\n";
        }
        // table header
        if (withHeader && ii == 0) {
            drawHorizontalLine();
        }
    }

    // last line
    drawHorizontalLine();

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
 * @param table   2D string table. First row is the header when @p withHeader is true.
 * @param withHeader  If true, treat row 0 as column names.
 * @param indent  Prefix string for each line (default: 4 spaces).
 */
template <class StringType = std::string_view>
    requires(std::is_same_v<StringType, std::string_view> || std::is_same_v<StringType, std::string>)
inline std::string FormatTree(const std::vector<std::vector<StringType>>& table, bool withHeader = true,
                              std::string_view indent = "  ")
{
    if (table.empty()) {
        return std::string(indent) + "(none)\n";
    }

    std::ostringstream out;

    // Key-value mode: 2 columns, no header
    if (!withHeader && !table.empty() && table[0].size() == 2) {
        size_t maxKey = 0;
        for (const auto& row : table) {
            if (!row.empty()) {
                maxKey = std::max(maxKey, std::string_view(row[0]).size());
            }
        }
        for (const auto& row : table) {
            if (row.size() >= 2) {
                out << indent << std::left << std::setw(static_cast<int>(maxKey + 2)) << std::string(row[0]) + ": "
                    << row[1] << "\n";
            }
        }
        return out.str();
    }

    // General table mode: compute column widths, render aligned columns
    size_t headerCount = withHeader ? 1 : 0;
    size_t dataStart = headerCount;

    std::vector<std::string_view> headers;
    if (withHeader && !table.empty()) {
        for (const auto& h : table[0]) {
            headers.emplace_back(h);
        }
    }

    if (table.size() <= dataStart) {
        out << indent << "(none)\n";
        return out.str();
    }

    // Compute max width per column (across header + data)
    size_t numCols = 0;
    for (const auto& row : table) {
        numCols = std::max(numCols, row.size());
    }
    std::vector<size_t> colWidths(numCols, 0);
    for (const auto& row : table) {
        for (size_t j = 0; j < row.size(); ++j) {
            // For multiline cells, use the longest line
            std::string_view cell(row[j]);
            size_t maxLine = 0;
            size_t pos = 0;
            while (pos < cell.size()) {
                auto nl = cell.find('\n', pos);
                size_t len = (nl == std::string_view::npos) ? cell.size() - pos : nl - pos;
                maxLine = std::max(maxLine, len);
                pos += len + 1;
            }
            colWidths[j] = std::max(colWidths[j], maxLine);
        }
    }

    // Print header
    if (withHeader) {
        out << indent;
        for (size_t j = 0; j < headers.size(); ++j) {
            out << std::left << std::setw(static_cast<int>(colWidths[j] + 2)) << headers[j];
        }
        out << "\n" << indent;
        for (size_t j = 0; j < headers.size(); ++j) {
            out << std::string(colWidths[j], '-');
            if (j + 1 < headers.size()) {
                out << "  ";
            }
        }
        out << "\n";
    }

    // Print data rows
    for (size_t i = dataStart; i < table.size(); ++i) {
        const auto& row = table[i];
        out << indent;
        for (size_t j = 0; j < row.size(); ++j) {
            out << std::left << std::setw(static_cast<int>(colWidths[j] + 2)) << row[j];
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
    size_t curPos = 0;
    while ((curPos = result.find("${", curPos)) != std::string::npos) {
        const size_t close = result.find('}', curPos + 2);
        if (close == std::string::npos) {
            break;
        }
        if (close == curPos + 2) { // "${}" is kept literally
            ++curPos;
            continue;
        }
        const std::string envName = result.substr(curPos + 2, close - curPos - 2);
        const char* envVal = std::getenv(envName.c_str());
        if (envVal == nullptr) {
            envVal = "";
        }
        result.replace(curPos, close + 1 - curPos, envVal);
        curPos += strlen(envVal);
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

inline bool StartsWith(std::string_view str, std::string_view pattern, bool ignoreCase = false)
{
    const size_t strLen = str.length();
    const size_t patternLen = pattern.length();
    if (strLen < patternLen || patternLen == 0) {
        return false;
    }

    if (ignoreCase) {
        for (size_t i = 0; i < patternLen; ++i) {
            if (CharToLower(pattern[i]) != CharToLower(str[i])) {
                return false;
            }
        }
        return true;
    }
    for (size_t i = 0; i < patternLen; ++i) {
        if (pattern[i] != str[i]) {
            return false;
        }
    }
    return true;
}

inline bool EndsWith(std::string_view str, std::string_view pattern, bool ignoreCase = false)
{
    const size_t strLen = str.length();
    const size_t patternLen = pattern.length();
    if (strLen < patternLen || patternLen == 0) {
        return false;
    }

    const size_t& beginPos = strLen - patternLen;
    if (ignoreCase) {
        for (size_t i = 0; i < patternLen; ++i) {
            if (CharToLower(pattern[i]) != CharToLower(str[beginPos + i])) {
                return false;
            }
        }
        return true;
    }
    for (size_t i = 0; i < patternLen; i++) {
        if (pattern[i] != str[beginPos + i]) {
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
inline size_t SafeUtf8TruncationLength(const char* utf8Str, size_t actualLength, size_t desiredLength) noexcept
{
    if (desiredLength >= actualLength) {
        return actualLength;
    }

    size_t truncatePos = desiredLength;
    constexpr uint8_t contByteMask = 0xC0;
    constexpr uint8_t contByteFlag = 0x80;

    if ((utf8Str[truncatePos] & contByteMask) != contByteFlag) {
        return truncatePos;
    }

    while (truncatePos > 0 && ((utf8Str[truncatePos] & contByteMask) == contByteFlag)) {
        --truncatePos;
    }

    return truncatePos;
}

} // namespace ibmw::common::util
