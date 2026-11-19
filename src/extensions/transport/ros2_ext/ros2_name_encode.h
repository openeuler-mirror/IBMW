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
std::string Ros2NameEncode(std::string_view str, bool up = true);

/**
 * @brief Ros2NameDecode
 *
 * @param[in] str string to be decoded
 * @return std::string decoded string
 */
std::string Ros2NameDecode(std::string_view str);

} // namespace ibmw::extensions::ros2_extension
