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

#include "doctor_command.h"
#include "extension_api/ibmw_cli_provider.h"

namespace {
constexpr char kName[] = "doctor";
constexpr char kDescription[] = "Check topics, DDS/ROS 2 QoS, module lifecycle results and runtime log levels";
const ibmw_cli_command_v1_t kCommands[] = {{
    .name = {kName, sizeof(kName) - 1},
    .description = {kDescription, sizeof(kDescription) - 1},
    .invoke = &RunDoctorCommand,
}};
} // namespace

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw_cli_entry_v1_t IbmwCliEntryV1()
{
    return {.abi_version = kIbmwCliAbiVersionV1,
            .struct_size = sizeof(ibmw_cli_entry_v1_t),
            .provider_name = {kName, sizeof(kName) - 1},
            .command_count = 1,
            .commands = kCommands};
}
