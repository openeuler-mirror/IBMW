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
#include <set>
#include <string>

#include "cli/command.h"
#include "engine/discovery/service_discovery.h"

namespace ibmw::cli::service {

ibmw::discovery::ServiceDiscoverySnapshot DiscoverServices(const Invocation& invocation);

// Full method name -> distinct request/response type pairs; server endpoints only.
using ServiceTypes = std::map<std::string, std::set<std::string>>;
ServiceTypes VisibleServices(
    const ibmw::discovery::ServiceDiscoverySnapshot& snapshot, bool include_hidden);

}  // namespace ibmw::cli::service
