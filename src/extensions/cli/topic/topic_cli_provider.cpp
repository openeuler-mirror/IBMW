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

#include "topic_command.h"

#include "extension_api/ibmw_cli_provider.h"

namespace {

constexpr char TOPIC_COMMAND_NAME[] = "topic";
constexpr char TOPIC_COMMAND_DESCRIPTION[] = "Inspect and publish topics";
constexpr char TOPIC_PROVIDER_NAME[] = "topic";

const ibmw_cli_command_v1_t CLI_COMMANDS[] = {{
    .name = {TOPIC_COMMAND_NAME, sizeof(TOPIC_COMMAND_NAME) - 1},
    .description = {TOPIC_COMMAND_DESCRIPTION, sizeof(TOPIC_COMMAND_DESCRIPTION) - 1},
    .invoke = &RunTopicCommand,
}};

} // namespace

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw_cli_entry_v1_t IbmwCliEntryV1()
{
    return ibmw_cli_entry_v1_t{
        .abi_version = kIbmwCliAbiVersionV1,
        .struct_size = sizeof(ibmw_cli_entry_v1_t),
        .provider_name = {TOPIC_PROVIDER_NAME, sizeof(TOPIC_PROVIDER_NAME) - 1},
        .command_count = 1,
        .commands = CLI_COMMANDS,
    };
}
