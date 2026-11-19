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

#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "MQTTAsync.h"
#include "yaml-cpp/yaml.h"

#include "engine/extension/extension_base.h"
#include "mqtt_ext/msg_handle_catalog.h"

namespace ibmw::extensions::mqtt_extension {

class MqttExtension : public ExtensionBase {
public:
    struct Options {
        std::string broker_addr;
        std::string client_id;
        uint32_t max_pkg_size_k = 1024;
        uint32_t reconnect_interval_ms = 1000;
        std::string truststore;
        std::string client_cert;
        std::string client_key;
        std::string client_key_password;
        std::string callback_executor_name;
        std::string username;
        std::string password;
        uint32_t keep_alive_s = 20;
        bool clean_session = true;
        // Check that the broker certificate matches the host name (TLS only).
        bool tls_verify_hostname = true;
        // How long startup waits for the first connect attempt (0: no wait).
        // The wait runs inside engine start: a shutdown request during it is
        // served once it ends.
        uint32_t start_connect_wait_ms = 3000;
    };

    // Paho takes the payload length as int: larger packages can not be sent.
    static constexpr uint32_t kMaxPkgSizeK = INT_MAX / 1024;

    static Options ParseOptions(const YAML::Node& node);

public:
    MqttExtension();
    ~MqttExtension() override;

    std::string_view Name() const noexcept override { return "mqtt_extension"; }

    bool OnInit(runtime::core::Engine* corePtr) override;
    void OnShutdown() override;

private:
    void SetSSL(MQTTAsync_connectOptions& connOpts, MQTTAsync_SSLOptions& sslOpts) const;
    void RegisterMqttRpcDriver();
    void RegisterMqttTransportDriver();
    void RegisterEngineHooks();

    // Connection management (TRANS-006/007/012): every attempt, initial or
    // after a lost connection, is made from connect_thread_ with the same full
    // option set (TLS, credentials). Paho callback threads never sleep, block
    // or recurse; they only record state and wake the thread.
    void BuildConnectOptions(MQTTAsync_connectOptions& connOpts, MQTTAsync_SSLOptions& sslOpts);
    int StartConnect();
    void RequestConnect(bool delayed);
    void ConnectLoop();
    void WaitFirstConnectAttempt();
    void MarkAttemptDone();
    void OnConnected();
    void OnConnectFailed(const char* message);
    void OnConnectLost(const char* cause);
    void RunReconnectHooksLocked();
    int OnMsgRecv(char* topic, int topicLen, MQTTAsync_message* message);

private:
    Options options_;

    std::atomic_bool stop_flag_ = false;

    MQTTAsync client_ = nullptr;
    std::shared_ptr<MsgHandleCatalog> msg_handle_catalog_ptr_;

    std::vector<std::function<void()>> reconnect_hook_;

    std::mutex conn_mutex_;
    std::condition_variable conn_cv_;
    bool connect_requested_ = false;
    std::chrono::steady_clock::time_point next_attempt_;
    bool connected_ = false;
    bool first_attempt_done_ = false;
    bool started_ = false;
    // Hooks call into drivers owned by the transport/service buses, which are
    // destroyed before this extension: disabled when the engine starts stopping.
    bool hooks_enabled_ = true;
    std::thread connect_thread_;
};

} // namespace ibmw::extensions::mqtt_extension
