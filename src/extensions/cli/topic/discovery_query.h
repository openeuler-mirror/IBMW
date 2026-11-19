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

#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "cli/command.h"
#include "engine/discovery/discovery_provider.h"

namespace ibmw::cli::topic {

ibmw::discovery::DiscoverySnapshot DiscoverTopics(const Invocation& invocation);
bool IsVisible(const ibmw::discovery::DiscoveredEndpoint& endpoint, bool include_hidden_topics);
std::string_view TopicName(const ibmw::discovery::DiscoveredEndpoint& endpoint);
std::string_view TypeName(const ibmw::discovery::DiscoveredEndpoint& endpoint);
std::vector<std::string> VisibleTopicNames(const ibmw::discovery::DiscoverySnapshot& snapshot,
                                           bool include_hidden_topics);
std::vector<ibmw::discovery::DiscoveredEndpoint> VisibleEndpoints(const ibmw::discovery::DiscoverySnapshot& snapshot,
                                                                  std::string_view topic_name,
                                                                  bool include_hidden_topics);
std::set<std::string> TopicTypes(const std::vector<ibmw::discovery::DiscoveredEndpoint>& endpoints);

} // namespace ibmw::cli::topic
