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

#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

#include "base/string_util.h"

namespace ibmw::common::util {

namespace string_kv_detail {

/**
 * @brief Insert one "key<msep>value" pair into the map, skipping pairs without separator and, if clear, empty keys.
 */
template <class StringType>
inline void InsertKeyValuePair(std::map<StringType, StringType>& result, std::string_view kvStr, std::string_view msep,
                               bool trim, bool clear)
{
    size_t msepPos = kvStr.find(msep);
    if (msepPos == std::string_view::npos) {
        return;
    }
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

} // namespace string_kv_detail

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
            string_kv_detail::InsertKeyValuePair(result, source.substr(vPosStart, vPosEnd - vPosStart), msep, trim,
                                                 clear);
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

} // namespace ibmw::common::util
