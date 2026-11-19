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

#include "ros2_ext/ros2_name_encode.h"

#include <cctype>
#include <iterator>

namespace ibmw::extensions::ros2_extension {

std::string Ros2NameEncode(std::string_view str, bool up)
{
    std::string retStr;
    retStr.reserve(str.length() * ROS2_ESCAPED_CHAR_LEN);

    for (unsigned char c : str) {
        if (std::isalnum(c) || c == '/') {
            retStr += static_cast<char>(c);
        } else {
            retStr += '_';
            retStr += static_cast<char>(ToHex(c >> ROS2_HEX_NIBBLE_BITS, up));
            retStr += static_cast<char>(ToHex(c & ROS2_HEX_LOW_NIBBLE_MASK, up));
        }
    }
    return retStr;
}

std::string Ros2NameDecode(std::string_view str)
{
    std::string retStr;
    retStr.reserve(str.length());

    for (const auto* it = str.begin(); it != str.end(); ++it) {
        if (*it == '_') {
            if (std::distance(it, str.end()) >= static_cast<std::ptrdiff_t>(ROS2_ESCAPED_CHAR_LEN)) {
                unsigned char high = FromHex(static_cast<unsigned char>(*(++it)));
                unsigned char low = FromHex(static_cast<unsigned char>(*(++it)));
                retStr += static_cast<char>((high << ROS2_HEX_NIBBLE_BITS) | low);
            } else {
                break;
            }
        } else {
            retStr += *it;
        }
    }

    return retStr;
}

} // namespace ibmw::extensions::ros2_extension
