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

#include <string>
#include <string_view>

#include "base/url_encode.h"

namespace ibmw::extensions::ros2_extension {

using ibmw::common::util::FromHex;
using ibmw::common::util::ToHex;

// An escaped character is '_' followed by two hex digits.
inline constexpr size_t ROS2_ESCAPED_CHAR_LEN = 3;
inline constexpr int ROS2_HEX_NIBBLE_BITS = 4;
inline constexpr int ROS2_HEX_LOW_NIBBLE_MASK = 0xF;

/**
 * @brief Ros2NameEncode
 *
 * @param[in] str string to be encoded
 * @param[in] up whether to encode to uppercase
 * @return std::string encoded string
 */
inline std::string Ros2NameEncode(std::string_view str, bool up = true)
{
    std::string ret_str;
    ret_str.reserve(str.length() * ROS2_ESCAPED_CHAR_LEN);

    for (unsigned char c : str) {
        if (std::isalnum(c) || c == '/') {
            ret_str += static_cast<char>(c);
        } else {
            ret_str += '_';
            ret_str += static_cast<char>(ToHex(c >> ROS2_HEX_NIBBLE_BITS, up));
            ret_str += static_cast<char>(ToHex(c & ROS2_HEX_LOW_NIBBLE_MASK, up));
        }
    }
    return ret_str;
}

/**
 * @brief Ros2NameDecode
 *
 * @param[in] str string to be decoded
 * @return std::string decoded string
 */
inline std::string Ros2NameDecode(std::string_view str)
{
    std::string ret_str;
    ret_str.reserve(str.length());

    for (const auto* it = str.begin(); it != str.end(); ++it) {
        if (*it == '_') {
            if (std::distance(it, str.end()) >= static_cast<std::ptrdiff_t>(ROS2_ESCAPED_CHAR_LEN)) {
                unsigned char high = FromHex(static_cast<unsigned char>(*(++it)));
                unsigned char low = FromHex(static_cast<unsigned char>(*(++it)));
                ret_str += static_cast<char>((high << ROS2_HEX_NIBBLE_BITS) | low);
            } else {
                break;
            }
        } else {
            ret_str += *it;
        }
    }

    return ret_str;
}

} // namespace ibmw::extensions::ros2_extension
