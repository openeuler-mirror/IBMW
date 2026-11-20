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
#include <utility>
#include <vector>

#include "gtest/gtest.h"

namespace ibmw::diag {
struct CommandResult {
    int code;
    std::string output;
    std::string error;
};

// Each test executable runs sequentially; capture is restored even on a throw.
inline CommandResult Capture(int (*entry)(int, const char* const *), const std::vector<std::string>& args)
{
    std::vector<const char*> argv;
    for (const auto& arg : args) {
        argv.push_back(arg.c_str());
    }
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    try {
        const int code = entry(static_cast<int>(argv.size()), argv.data());
        auto output = testing::internal::GetCapturedStdout();
        auto error = testing::internal::GetCapturedStderr();
        return {code, std::move(output), std::move(error)};
    } catch (...) {
        (void)testing::internal::GetCapturedStdout();
        (void)testing::internal::GetCapturedStderr();
        throw;
    }
}
} // namespace ibmw::diag
