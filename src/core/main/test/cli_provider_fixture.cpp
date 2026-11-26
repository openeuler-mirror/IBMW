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

#include <string_view>
#include <vector>

#include "extension_api/ibmw_cli_provider.h"

namespace {

// Exit codes main_test.cpp checks for: the provider saw the expected arguments or not.
constexpr int ARGUMENTS_MATCH = 17;
constexpr int ARGUMENTS_MISMATCH = 19;

int Invoke(int argc, const char* const * argv)
{
    using Args = std::vector<std::string_view>;
    const Args args(argv, argv + argc);
    for (const std::string_view command : {"bag", "topic", "inspect"}) {
        if (args == Args{command, "--help"}) {
            return ARGUMENTS_MATCH;
        }
    }
    if (!args.empty() && args[0] == "bag") {
        return args == Args{"bag", "record", "--help", "two words"} ? ARGUMENTS_MATCH : ARGUMENTS_MISMATCH;
    }
    for (const std::string_view command : {"inspect", "topic"}) {
        if (args == Args{command, "--help", "two words"}) {
            return ARGUMENTS_MATCH;
        }
    }
    return ARGUMENTS_MISMATCH;
}

const ibmw_cli_command_v1_t kCommands[] = {{{"inspect", 7}, {"Fixture command", 15}, &Invoke},
                                           {{"topic", 5}, {"Topic fixture", 13}, &Invoke},
                                           {{"bag", 3}, {"Bag fixture", 11}, &Invoke}};

} // namespace

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw_cli_entry_v1_t IbmwCliEntryV1()
{
    return {kIbmwCliAbiVersionV1, sizeof(ibmw_cli_entry_v1_t), {"fixture", 7}, 3, kCommands};
}
