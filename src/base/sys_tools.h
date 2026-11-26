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

#include <limits.h>
#include <unistd.h>

namespace ibmw::common::util {

/**
 * @brief get current executable path
 */
inline std::string GetExecutablePath()
{
    std::string path;
    char buffer[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    // readlink truncates silently: a full buffer may be a cut-off path.
    if (len != -1 && static_cast<size_t>(len) < sizeof(buffer) - 1) {
        path.assign(buffer, static_cast<size_t>(len));
    }
    return path;
}

/**
 * @brief get current process pid
 */
inline std::string GetCurrentProcessPid()
{
    return std::to_string(getpid());
}

} // namespace ibmw::common::util
