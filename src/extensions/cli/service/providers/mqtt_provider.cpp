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

#include <MQTTAsync.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string_view>
#include "engine/discovery/service_discovery_protocol.h"

namespace ibmw::discovery {
namespace {
using namespace std::chrono_literals;
class Provider final : public ServiceDiscoveryProvider {
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        bool completed = false;
        std::string error;
        ServiceDiscoverySource source;
        std::map<std::string, ServiceDiscoverySnapshot> snapshots;
    };
    struct Client {
        MQTTAsync value = nullptr;
        ~Client()
        {
            if (!value) {
                return;
            }
            MQTTAsync_disconnectOptions options = MQTTAsync_disconnectOptions_initializer;
            options.timeout = 0;
            MQTTAsync_disconnect(value, &options);
            MQTTAsync_destroy(&value);
        }
    };
    static void Success(void* context, MQTTAsync_successData*)
    {
        auto& state = *static_cast<State*>(context);
        std::lock_guard lock(state.mutex);
        state.completed = true;
        state.changed.notify_all();
    }
    // The callbacks run on Paho C threads: no exception may leave them.
    static void SetError(State& state, const char* error) noexcept
    {
        std::lock_guard lock(state.mutex);
        try {
            state.error = error;
        } catch (...) {
            // Out of memory: the waiter reaches its deadline instead.
        }
        state.changed.notify_all();
    }
    static void Failure(void* context, MQTTAsync_failureData* data)
    {
        constexpr std::string_view FAILURE_PREFIX = "MQTT discovery operation failed (";
        constexpr std::string_view FAILURE_SUFFIX = ").";
        auto& state = *static_cast<State*>(context);
        std::array<char, 64> error{};
        // Fits: fixed text plus one int; the last byte stays zero.
        char* const numberEnd = error.data() + error.size() - FAILURE_SUFFIX.size() - 1;
        char* p = std::copy(FAILURE_PREFIX.begin(), FAILURE_PREFIX.end(), error.data());
        p = std::to_chars(p, numberEnd, data ? data->code : -1).ptr;
        std::copy(FAILURE_SUFFIX.begin(), FAILURE_SUFFIX.end(), p);
        SetError(state, error.data());
    }
    static void Lost(void* context, char*)
    {
        SetError(*static_cast<State*>(context), "MQTT broker connection was lost.");
    }
    static int Arrived(void* context, char* topic, int, MQTTAsync_message* message)
    {
        auto& state = *static_cast<State*>(context);
        try {
            if (message->retained) {
                throw std::runtime_error("Unexpected retained MQTT service directory.");
            }
            auto snapshot = service_protocol::Decode(
                {static_cast<const char*>(message->payload), static_cast<size_t>(message->payloadlen)}, state.source);
            if (!snapshot.services.empty()) {
                const auto instance = snapshot.services.front().runtime_id;
                std::lock_guard lock(state.mutex);
                state.snapshots.insert_or_assign(instance, std::move(snapshot));
            }
            state.changed.notify_all();
        } catch (const std::exception& error) {
            SetError(state, error.what());
        } catch (...) {
            SetError(state, "Cannot decode MQTT service directory.");
        }
        MQTTAsync_freeMessage(&message);
        MQTTAsync_free(topic);
        return 1;
    }
    static void Check(int code)
    {
        if (code != MQTTASYNC_SUCCESS) {
            throw std::runtime_error("MQTT discovery operation failed (" + std::to_string(code) + ").");
        }
    }
    static void Wait(State& state, std::chrono::steady_clock::time_point deadline)
    {
        std::unique_lock lock(state.mutex);
        if (!state.changed.wait_until(lock, deadline, [&state] { return state.completed || !state.error.empty(); })) {
            throw std::runtime_error("MQTT discovery timed out.");
        }
        if (!state.error.empty()) {
            throw std::runtime_error(state.error);
        }
        state.completed = false;
    }

    static constexpr int KEEP_ALIVE_SECONDS = 10;
    static constexpr auto REQUEST_INTERVAL = 200ms;

    // Returns whether the broker uses TLS.
    static bool ValidateBroker(const ServiceDiscoveryOptions& options)
    {
        if (!options.endpoint.starts_with("tcp://") && !options.endpoint.starts_with("ssl://")) {
            throw std::invalid_argument("MQTT broker must use tcp://host:port or ssl://host:port.");
        }
        const bool tls = options.endpoint.starts_with("ssl://");
        const auto& tlsOptions = options.mqtt_tls;
        if (tlsOptions.client_cert.empty() != tlsOptions.client_key.empty()) {
            throw std::invalid_argument("MQTT client certificate and key must be supplied together.");
        }
        if (!tls && !tlsOptions.Empty()) {
            throw std::invalid_argument("MQTT TLS credentials require an ssl:// broker.");
        }
        service_protocol::ParseServerAddress(options.endpoint, tls ? "ssl" : "tcp");
        return tls;
    }

    static void Connect(Client& client, State& state, const ServiceDiscoveryTlsOptions& tlsOptions, bool tls,
                        std::chrono::steady_clock::time_point deadline)
    {
        MQTTAsync_connectOptions connect = MQTTAsync_connectOptions_initializer;
        MQTTAsync_SSLOptions ssl = MQTTAsync_SSLOptions_initializer;
        ssl.enableServerCertAuth = 1;
        ssl.verify = 1;
        ssl.trustStore = tlsOptions.truststore.empty() ? nullptr : tlsOptions.truststore.c_str();
        ssl.keyStore = tlsOptions.client_cert.empty() ? nullptr : tlsOptions.client_cert.c_str();
        ssl.privateKey = tlsOptions.client_key.empty() ? nullptr : tlsOptions.client_key.c_str();
        connect.ssl = tls ? &ssl : nullptr;
        connect.context = &state;
        connect.onSuccess = Success;
        connect.onFailure = Failure;
        connect.cleansession = 1;
        connect.keepAliveInterval = KEEP_ALIVE_SECONDS;
        connect.connectTimeout =
            1 +
            std::max<int64_t>(
                0,
                std::chrono::duration_cast<std::chrono::seconds>(deadline - std::chrono::steady_clock::now()).count());
        Check(MQTTAsync_connect(client.value, &connect));
        Wait(state, deadline);
    }

    static void Subscribe(Client& client, State& state, const std::string& replyTopic,
                          std::chrono::steady_clock::time_point deadline)
    {
        MQTTAsync_responseOptions subscribe = MQTTAsync_responseOptions_initializer;
        subscribe.context = &state;
        subscribe.onSuccess = Success;
        subscribe.onFailure = Failure;
        Check(MQTTAsync_subscribe(client.value, replyTopic.c_str(), 1, &subscribe));
        Wait(state, deadline);
    }

    static void RequestDirectories(Client& client, State& state, const std::string& replyTopic,
                                   std::chrono::steady_clock::time_point deadline)
    {
        while (std::chrono::steady_clock::now() < deadline) {
            MQTTAsync_message request = MQTTAsync_message_initializer;
            request.payload = const_cast<char*>(replyTopic.data());
            request.payloadlen = static_cast<int>(replyTopic.size());
            request.qos = 1;
            Check(MQTTAsync_sendMessage(client.value, service_protocol::kMqttRequestTopic, &request, nullptr));
            std::unique_lock lock(state.mutex);
            state.changed.wait_until(lock, std::min(deadline, std::chrono::steady_clock::now() + REQUEST_INTERVAL),
                                     [&state] { return !state.error.empty(); });
            if (!state.error.empty()) {
                break;
            }
        }
    }

    static ServiceDiscoverySnapshot CollectSnapshots(State& state)
    {
        std::lock_guard lock(state.mutex);
        ServiceDiscoverySnapshot result;
        for (auto& [id, snapshot] : state.snapshots) {
            result.services.insert(result.services.end(), snapshot.services.begin(), snapshot.services.end());
        }
        result.sources.push_back({.source = state.source,
                                  .status = state.error.empty() ? DiscoveryStatus::kReady : DiscoveryStatus::kError,
                                  .message = state.error});
        return result;
    }

public:
    ServiceDiscoverySnapshot Query(const ServiceDiscoveryOptions& options,
                                   std::chrono::steady_clock::time_point deadline) override
    {
        const bool tls = ValidateBroker(options);
        State state;
        state.source = DescribeSource(options);
        Client client; // Destroy callbacks before their State.
        const auto id = "ibmw-service-" + service_protocol::NewInstanceId();
        const auto replyTopic = std::string(service_protocol::kMqttReplyPrefix) + service_protocol::NewInstanceId();
        Check(MQTTAsync_create(&client.value, options.endpoint.c_str(), id.c_str(), MQTTCLIENT_PERSISTENCE_NONE,
                               nullptr));
        Check(MQTTAsync_setCallbacks(client.value, &state, Lost, Arrived, nullptr));
        Connect(client, state, options.mqtt_tls, tls, deadline);
        Subscribe(client, state, replyTopic, deadline);
        RequestDirectories(client, state, replyTopic, deadline);
        return CollectSnapshots(state);
    }
};
} // namespace
} // namespace ibmw::discovery

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw::discovery::ServiceDiscoveryPluginV1 IbmwServiceDiscoveryEntryV1()
{
    using namespace ibmw::discovery;
    return {.backend = ServiceDiscoveryBackend::kMqtt,
            .create = [] { return static_cast<ServiceDiscoveryProvider*>(new Provider); },
            .destroy = [](ServiceDiscoveryProvider* provider) noexcept { delete provider; }};
}
