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
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/discovery/service_discovery_protocol.h"
#include "engine/service/service_driver.h"
#include "extension_api/ibmw_service_client_readiness.h"
#include "cpp/service/rpc_status.h"
#include "cpp/util/buffer.h"
#include "engine/rpc_client_tool.h"
#include "mqtt_ext/msg_handle_catalog.h"

namespace ibmw::extensions::mqtt_extension {

class MqttRpcDriver : public runtime::core::service::ServiceDriver, public ibmw::extension::ServiceClientReadinessV1 {
public:
    struct Options {
        std::string timeout_executor;

        struct ClientOptions {
            std::string func_name;
            std::string server_mqtt_id;
            int qos = 2;
        };
        std::vector<ClientOptions> clients_options;

        struct ServerOptions {
            std::string func_name;
            bool allow_share = true;
            int qos = 2;
        };
        std::vector<ServerOptions> servers_options;
    };

public:
    MqttRpcDriver(const std::string& clientId, MQTTAsync& client, uint32_t maxPkgSize,
                  const std::shared_ptr<MsgHandleCatalog>& msgHandleCatalogPtr)
        : client_id_(clientId), client_(client), max_pkg_size_(maxPkgSize), msg_handle_catalog_ptr_(msgHandleCatalogPtr)
    {}

    ~MqttRpcDriver() override;

    std::string_view Name() const noexcept override { return "mqtt"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;
    bool IsClientReady(std::string_view module, std::string_view function) const noexcept override;

    void SetServiceCatalog(const runtime::core::service::ServiceCatalog* serviceCatalogPtr) noexcept override
    {
        service_catalog_ptr_ = serviceCatalogPtr;
    }

    bool RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept override;
    bool RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept override;
    void Call(
        const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept override;

    void RegisterGetExecutorFunc(const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

    void SubscribeMqttTopic();
    void UnSubscribeMqttTopic();

private:
    struct SubscriptionStatus {
        std::atomic_size_t pending{0};
        std::atomic_bool failed{false};
    };
    using SubscriptionBatch = std::unordered_map<std::string, std::shared_ptr<SubscriptionStatus>>;
    std::shared_ptr<SubscriptionBatch> subscriptions_;
    void ReturnRspWithStatusCode(const std::string& mqttPubTopic, // passed to MQTT as a C string
                                 int qos, std::string_view serializationType, const char* reqIdBuf, uint32_t code);
    void HandleServiceRequest(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper, int qos,
                              const MQTTAsync_message* message);
    void SendServiceResponse(runtime::core::service::ServiceMessageFrame& serviceInvokeWrapper, int qos,
                             const std::string& serializationType, const std::string& mqttPubTopic,
                             const char* reqIdBuf, ibmw::rpc::Status status);
    void HandleClientResponse(const std::string& func, const MQTTAsync_message* message);
    bool ResolveCallTarget(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                           std::string_view realFuncName, std::string& serverMqttId, int& qos);
    bool RecordCall(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                    uint32_t& curReqId);
    std::shared_ptr<ibmw::util::BufferArrayView> SerializeRequest(
        runtime::core::service::ServiceMessageFrame& clientCallWrapper, std::string_view serializationType,
        const std::string& mqttSubTopic);
    bool CheckRequestSize(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                          const ibmw_string_view_array_t& metaKeyVals, size_t mqttPkgSize);
    int PublishRequest(std::vector<char>& msgBufVec, int qos, const std::string& serverMqttId,
                       std::string_view realFuncName);
    void CallImpl(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                  std::optional<uint32_t>& recordedReqId);
    void FailRecordedCall(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                          const std::optional<uint32_t>& recordedReqId, uint32_t code) noexcept;

private:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    std::shared_ptr<ibmw::discovery::service_protocol::Catalog> discovery_catalog_ =
        std::make_shared<ibmw::discovery::service_protocol::Catalog>();
    Options options_;
    std::atomic<State> state_ = State::kPreInit;

    const runtime::core::service::ServiceCatalog* service_catalog_ptr_ = nullptr;

    std::function<executor::ExecutorHandle(std::string_view)> get_executor_func_;

    std::string client_id_;
    MQTTAsync& client_;
    uint32_t max_pkg_size_;

    struct MqttSubInfo {
        std::string topic;
        int qos;
    };
    std::vector<MqttSubInfo> sub_info_vec_;

    std::shared_ptr<MsgHandleCatalog> msg_handle_catalog_ptr_;

    std::atomic_uint32_t req_id_{runtime::core::util::RandomReqIdStart()};

    struct ClientCfgInfo {
        std::string server_mqtt_id;
        int qos;
    };
    std::unordered_map<std::string_view, ClientCfgInfo> client_cfg_info_map_;

    std::unique_ptr<runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>>>
        client_tool_ptr_;
};

} // namespace ibmw::extensions::mqtt_extension
