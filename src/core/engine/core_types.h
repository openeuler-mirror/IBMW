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

// Consolidated core type definitions: version, topic metadata, module info.

#pragma once

#include <string>

#include "base/ibmw_config.h"
#include "c/logger/logger_base.h"
#include "cpp/transport/topic_descriptor.h"

namespace ibmw::runtime::core::util {

// ---------------------------------------------------------------------------
// Version
// ---------------------------------------------------------------------------
constexpr const char* GetIbmwVersion()
{
    return IBMW_RUNTIME_VERSION;
}

// ---------------------------------------------------------------------------
// TopicMetaKey — composite key for topic+msg_type lookups
// ---------------------------------------------------------------------------
using ibmw::transport::TopicMetaKey;

// ---------------------------------------------------------------------------
// ModuleDetailInfo — per-module metadata
// ---------------------------------------------------------------------------
struct ModuleDetailInfo {
    // base info
    std::string module_name;
    std::string pkg_path;

    // detail info
    uint32_t major_version = 0;
    uint32_t minor_version = 0;
    uint32_t patch_version = 0;
    uint32_t build_version = 0;

    std::string author;
    std::string description;

    // options
    ibmw_log_level_t log_lvl = ibmw_log_level_t::IBMW_LOG_LEVEL_TRACE;
    bool use_default_log_lvl = true;
    std::string cfg_file_path;
};

} // namespace ibmw::runtime::core::util
