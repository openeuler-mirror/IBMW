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

// API-051: the helpers have external (inline) linkage and return the exact
// executable path.

#include "base/sys_tools.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

namespace ibmw::common::util {
namespace {

TEST(SysTools, ExecutablePathMatchesProcSelfExe)
{
    const auto path = GetExecutablePath();
    EXPECT_EQ(path, std::filesystem::read_symlink("/proc/self/exe").string());
}

TEST(SysTools, PidMatchesGetpid)
{
    EXPECT_EQ(GetCurrentProcessPid(), std::to_string(getpid()));
}

} // namespace
} // namespace ibmw::common::util
