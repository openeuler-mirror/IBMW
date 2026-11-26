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

#include <algorithm>
#include <map>
#include <string>
#include <thread>
#include "engine/discovery/service_discovery_protocol.h"
#include "zenoh_ext/discovery/zenoh_discovery_util.h"
#include "zenoh_ext/key_expr.h"

namespace ibmw::discovery {
namespace {
using namespace std::chrono_literals;
using zenoh_detail::Check;
using zenoh_detail::Owned;
using Snapshots = std::map<std::string, ServiceDiscoverySnapshot>;

constexpr int64_t MAX_SCOUTING_DELAY_MS = 500;
constexpr size_t REPLY_CHANNEL_CAPACITY = 64;
constexpr auto QUERY_INTERVAL = 200ms;
constexpr auto RECEIVE_POLL_INTERVAL = 5ms;

void HandleReply(const z_owned_reply_t& reply, const ServiceDiscoverySource& source, Snapshots& snapshots,
                 std::string& failure)
{
    try {
        if (!z_reply_is_ok(z_loan(reply))) {
            throw std::runtime_error("Zenoh service directory returned an error.");
        }
        const auto* sample = z_reply_ok(z_loan(reply));
        auto snapshot = service_protocol::Decode(zenoh_detail::ReadBytes(z_sample_payload(sample)), source);
        if (!snapshot.services.empty()) {
            const auto instance = snapshot.services.front().runtime_id;
            snapshots.insert_or_assign(instance, std::move(snapshot));
        }
    } catch (const std::exception& error) {
        failure = error.what();
    }
}

void ReceiveReplies(const z_owned_fifo_handler_reply_t& replies, std::chrono::steady_clock::time_point next,
                    const ServiceDiscoverySource& source, Snapshots& snapshots, std::string& failure)
{
    while (std::chrono::steady_clock::now() < next) {
        Owned<z_owned_reply_t> reply;
        const auto code = z_fifo_handler_reply_try_recv(z_loan(replies), &reply.value);
        if (code == Z_OK) {
            HandleReply(reply.value, source, snapshots, failure);
        } else if (code == Z_CHANNEL_NODATA || code == Z_CHANNEL_DISCONNECTED) {
            std::this_thread::sleep_for(RECEIVE_POLL_INTERVAL);
        } else {
            Check(code, "Receive Zenoh service directory");
        }
    }
}

class Provider final : public ServiceDiscoveryProvider {
public:
    ~Provider() override
    {
        if (z_internal_check(session_.value)) {
            z_close(z_loan_mut(session_.value), nullptr);
        }
    }
    ServiceDiscoverySnapshot Query(const ServiceDiscoveryOptions& requested,
                                   std::chrono::steady_clock::time_point deadline) override
    {
        // Same domain spelling as the RPC driver's limit_domain: surrounding slashes ignored.
        auto options = requested;
        options.zenoh_domain = extensions::zenoh_extension::NormalizeLimitDomain(requested.zenoh_domain);
        const auto source = DescribeSource(options);
        OpenSession(options, deadline);
        const auto selector = service_protocol::ZenohPrefix(options.zenoh_domain) + "*";
        z_view_keyexpr_t key;
        Check(z_view_keyexpr_from_str(&key, selector.c_str()), "Create service discovery selector");
        Snapshots snapshots;
        std::string failure;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto next = std::min(deadline, std::chrono::steady_clock::now() + QUERY_INTERVAL);
            QueryOnce(key, next, source, snapshots, failure);
        }
        ServiceDiscoverySnapshot result;
        for (const auto& [instance, snapshot] : snapshots) {
            result.services.insert(result.services.end(), snapshot.services.begin(), snapshot.services.end());
        }
        result.sources.push_back({.source = source,
                                  .status = failure.empty() ? DiscoveryStatus::kReady : DiscoveryStatus::kError,
                                  .message = failure});
        return result;
    }

private:
    void OpenSession(const ServiceDiscoveryOptions& options, std::chrono::steady_clock::time_point deadline)
    {
        Owned<z_owned_config_t> config;
        if (options.zenoh_config.empty()) {
            z_config_default(&config.value);
        } else {
            Check(zc_config_from_file(&config.value, options.zenoh_config.c_str()), "Load Zenoh configuration");
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            throw std::runtime_error("Zenoh service discovery timed out.");
        }
        const auto timeout = std::to_string(remaining);
        // Native profiles can request infinite connection retries. Bound this
        // observer's session setup by the CLI deadline, without changing the file.
        for (const auto* path : {"connect/timeout_ms", "listen/timeout_ms", "scouting/timeout"}) {
            Check(zc_config_insert_json5(z_loan_mut(config.value), path, timeout.c_str()),
                  "Set Zenoh discovery timeout");
        }
        const auto delay = std::to_string(std::min<int64_t>(MAX_SCOUTING_DELAY_MS, remaining / 2));
        Check(zc_config_insert_json5(z_loan_mut(config.value), "scouting/delay", delay.c_str()),
              "Set Zenoh scouting delay");
        Check(z_open(&session_.value, z_move(config.value), nullptr), "Open Zenoh service discovery session");
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("Zenoh service discovery timed out during session setup.");
        }
    }

    void QueryOnce(const z_view_keyexpr_t& key, std::chrono::steady_clock::time_point next,
                   const ServiceDiscoverySource& source, Snapshots& snapshots, std::string& failure)
    {
        Owned<z_owned_closure_reply_t> callback;
        Owned<z_owned_fifo_handler_reply_t> replies;
        z_fifo_channel_reply_new(&callback.value, &replies.value, REPLY_CHANNEL_CAPACITY);
        z_get_options_t queryOptions;
        z_get_options_default(&queryOptions);
        queryOptions.target = Z_QUERY_TARGET_ALL;
        queryOptions.consolidation = z_query_consolidation_none();
        queryOptions.timeout_ms = std::max<int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(next - std::chrono::steady_clock::now()).count());
        Check(z_get(z_loan(session_.value), z_loan(key), "", z_move(callback.value), &queryOptions),
              "Query Zenoh service directory");
        ReceiveReplies(replies.value, next, source, snapshots, failure);
    }

    Owned<z_owned_session_t> session_;
};
} // namespace
} // namespace ibmw::discovery

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw::discovery::ServiceDiscoveryPluginV1 IbmwServiceDiscoveryEntryV1()
{
    using namespace ibmw::discovery;
    return {.backend = ServiceDiscoveryBackend::kZenoh,
            .create = [] { return static_cast<ServiceDiscoveryProvider*>(new Provider); },
            .destroy = [](ServiceDiscoveryProvider* provider) noexcept { delete provider; }};
}
