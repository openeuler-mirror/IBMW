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
#include <cstddef>
#include "nlohmann/json.hpp"
#include "yaml-cpp/yaml.h"
namespace ibmw::cli::topic {
using Json = nlohmann::json;
inline constexpr size_t MAX_MESSAGE_YAML_DEPTH = 128;
// Converts a YAML message to JSON; quoted scalars stay strings. Throws std::runtime_error
// on too deep nesting, non-scalar or duplicate map keys and non-finite numbers.
Json FromYaml(const YAML::Node& node, size_t depth = 0);

} // namespace ibmw::cli::topic
