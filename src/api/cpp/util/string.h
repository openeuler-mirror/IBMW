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

#include <cstring>
#include <string>

#include "c/util/string.h"

namespace ibmw::util {

inline ibmw_string_view_t ToIbmwStringView(const std::string& s)
{
    return ibmw_string_view_t{s.c_str(), s.size()};
}

inline ibmw_string_view_t ToIbmwStringView(std::string_view s)
{
    return ibmw_string_view_t{s.data(), s.size()};
}

// A null pointer is treated as an empty string.
inline ibmw_string_view_t ToIbmwStringView(const char* s)
{
    return s ? ibmw_string_view_t{s, strlen(s)} : ibmw_string_view_t{nullptr, 0};
}

inline std::string_view ToStdStringView(ibmw_string_view_t s)
{
    return s.str ? std::string_view(s.str, s.len) : std::string_view();
}

inline std::string ToStdString(ibmw_string_view_t s)
{
    return s.str ? std::string(s.str, s.len) : std::string();
}

} // namespace ibmw::util
