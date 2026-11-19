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
#include <thread>
#include "engine/discovery/service_discovery_protocol.h"
#include "zenoh_discovery_util.h"

namespace ibmw::discovery {
class ZenohServiceDiscoveryResponder {
public:
    ~ZenohServiceDiscoveryResponder() { Stop(); }
    service_protocol::Catalog& Catalog() noexcept { return catalog_; }
    void Start(const z_loaned_session_t* session, std::string_view domain);
    void Stop() noexcept;

private:
    void Serve();
    service_protocol::Catalog catalog_;
    std::string key_;
    zenoh_detail::Owned<z_owned_queryable_t> queryable_;
    zenoh_detail::Owned<z_owned_ring_handler_query_t> queries_;
    std::jthread worker_;
};
} // namespace ibmw::discovery
