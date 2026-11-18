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

#include <stdexcept>
#include "cli/command.h"

namespace ibmw::cli::topic {
inline std::string OptionValue(const Invocation& invocation, const std::string& name,
                               std::string fallback = {}) {
  const auto it = invocation.options.find(name);
  if (it == invocation.options.end()) return fallback;
  if (it->second.size() != 1 || it->second.front().empty()) {
    throw std::invalid_argument(name + " requires exactly one nonempty value.");
  }
  return it->second.front();
}

}  // namespace ibmw::cli::topic
