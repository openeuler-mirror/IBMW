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

#include "bag_command.h"

#include "extension_api/ibmw_cli_provider.h"

namespace {

constexpr char kBagCommandName[] = "bag";
constexpr char kBagCommandDescription[] =
    "Record, play, convert, or inspect bag data";
constexpr char kBagProviderName[] = "bag";

const ibmw_cli_command_v1_t kCliCommands[] = {{
    .name = {kBagCommandName, sizeof(kBagCommandName) - 1},
    .description = {kBagCommandDescription,
                    sizeof(kBagCommandDescription) - 1},
    .invoke = &IbmwRunBagCommand,
}};

}  // namespace

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw_cli_entry_v1_t IbmwCliEntryV1() {
  return ibmw_cli_entry_v1_t{
      .abi_version = kIbmwCliAbiVersionV1,
      .struct_size = sizeof(ibmw_cli_entry_v1_t),
      .provider_name = {kBagProviderName,
                        sizeof(kBagProviderName) - 1},
      .command_count = 1,
      .commands = kCliCommands,
  };
}
