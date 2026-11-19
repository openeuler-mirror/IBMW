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
#include <optional>
#include <string_view>

#include "c/logger/logger_base.h"

namespace ibmw::runtime::core::logger {

class LogLevelTool {
public:
    static std::string_view GetLogLevelName(ibmw_log_level_t lvl) { return kLvlNameArray[static_cast<uint32_t>(lvl)]; }

    // Unknown names map to Off; use TryGetLogLevelFromName to detect them.
    static ibmw_log_level_t GetLogLevelFromName(std::string_view lvl_name)
    {
        return TryGetLogLevelFromName(lvl_name).value_or(ibmw_log_level_t::IBMW_LOG_LEVEL_OFF);
    }

    // Case-insensitive; std::nullopt for an unknown name.
    static std::optional<ibmw_log_level_t> TryGetLogLevelFromName(std::string_view lvl_name)
    {
        for (int ii = 0; ii <= ibmw_log_level_t::IBMW_LOG_LEVEL_OFF; ++ii) {
            if (lvl_name.size() != kLvlNameArray[ii].size()) {
                continue;
            }
            if (strncasecmp(lvl_name.data(), kLvlNameArray[ii].data(), lvl_name.size()) == 0) {
                return static_cast<ibmw_log_level_t>(ii);
            }
        }
        return std::nullopt;
    }

private:
    static constexpr std::string_view kLvlNameArray[ibmw_log_level_t::IBMW_LOG_LEVEL_OFF + 1] = {
        "Trace", "Debug", "Info", "Warn", "Error", "Fatal", "Off"};
};
} // namespace ibmw::runtime::core::logger
