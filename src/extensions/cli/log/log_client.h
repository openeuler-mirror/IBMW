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

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "cli/command.h"

namespace ibmw::cli::log {

struct CallFailure {
    int exit_code;
};

// Reuse service-call connection options and --service; positional arguments are
// ignored. An empty module list queries every registered logger in that service.
// Returns validated, uppercase levels without printing the result. Transport
// diagnostics use diagnostic_name; transport failures preserve their exit code.
std::map<std::string, std::string> QueryLogLevels(const Invocation& connection,
                                                  const std::vector<std::string>& module_names,
                                                  std::string_view diagnostic_name = "ibmw log");

void SetLogLevel(const Invocation& connection, std::string_view module_name, std::string_view level,
                 std::string_view diagnostic_name = "ibmw log");

} // namespace ibmw::cli::log
