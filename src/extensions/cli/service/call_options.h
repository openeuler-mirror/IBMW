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

#include <chrono>
#include <string>
#include <vector>
#include "cli/command.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::cli::service {
struct CallOptions {
    std::string backend;
    std::string service;
    std::string type;
    std::string request;
    std::string serialization;
    std::vector<std::string> packages;
    std::chrono::milliseconds timeout{5000};
    std::chrono::milliseconds discovery_timeout{2000};
    YAML::Node root;
};
void AddCallOptions(Command& command);
void AddCallTransportOptions(Command& command, bool native_ros2 = true);
CallOptions ParseCallOptions(const Invocation& invocation);
std::string CallLibrary(std::string_view filename);
} // namespace ibmw::cli::service
