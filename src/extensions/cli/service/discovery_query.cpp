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

#include "discovery_query.h"

#include <iostream>

#include "discovery_options.h"

namespace ibmw::cli::service {

ibmw::discovery::ServiceDiscoverySnapshot DiscoverServices(const Invocation& invocation)
{
    auto snapshot =
        ibmw::discovery::DiscoverServices(ParseDiscoveryOptions(invocation), ParseDiscoveryTimeout(invocation));
    for (const auto& source : snapshot.sources) {
        if (source.status != ibmw::discovery::DiscoveryStatus::kReady) {
            std::cerr << "ibmw service: error: " << ibmw::discovery::BackendName(source.source.backend) << ": "
                      << source.message << '\n';
        }
    }
    return snapshot;
}

ServiceTypes VisibleServices(const ibmw::discovery::ServiceDiscoverySnapshot& snapshot, bool include_hidden)
{
    ServiceTypes result;
    for (const auto& endpoint : snapshot.services) {
        const auto& service = endpoint.advertisement;
        if (!service.server || (!include_hidden && service.hidden)) {
            continue;
        }
        result[service.service_name].insert(
            endpoint.type_name.empty() ? service.request_type + " -> " + service.response_type : endpoint.type_name);
    }
    return result;
}

} // namespace ibmw::cli::service
