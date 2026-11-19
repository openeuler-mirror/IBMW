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

#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core::util {

std::string CheckYamlNodes(YAML::Node standard_node, YAML::Node checked_node, const std::string& path,
                           uint32_t level = 0);

// Expands ${ENV} in every scalar (keys and values) of an already parsed tree,
// so an environment value can never add YAML structure (CORE-020).
void ReplaceEnvVarsInScalars(YAML::Node node);

} // namespace ibmw::runtime::core::util
