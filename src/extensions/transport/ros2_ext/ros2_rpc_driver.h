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

#include "cpp/executor/executor.h"
#include "engine/service/service_driver.h"
#include "extension_api/ibmw_service_client_readiness.h"
#include "engine/service/service_driver_tools.h"
#include "rclcpp/rclcpp.hpp"
#include "ros2_ext/global.h"
#include "ros2_ext/ros2_adapter_rpc_client.h"
#include "ros2_ext/ros2_adapter_rpc_server.h"
#include "ros2_ext/ros2_name_encode.h"

namespace ibmw::extensions::ros2_extension {

class Ros2RpcDriver : public runtime::core::service::ServiceDriver, public ibmw::extension::ServiceClientReadinessV1 {
public:
    struct Options {
        struct QosOptions {
            /**
             * @brief history options
             * @param keep_last: Keep the most recent records (cache up to N records, which can be configured through
             * the queue length option)
             * @param keep_all: Keep all records (caches all records, but is limited to the maximum resource that can be
             * configured by the underlying middleware)
             * @param default: System default
             */
            std::string history = "default";

            /**
             * @brief queue depth option (only used with Keep_last)
             */
            int32_t depth = 10;

            /**
             * @brief Reliability Options
             * @param reliable: Reliable (when the message is lost, it will be resent and retransmitted repeatedly to
             * ensure the successful data transmission)
             * @param best_effort: Try to transfer data but do not guarantee successful transmission, data may be lost
             * when the network is unstable
             * @param default: System default
             */
            std::string reliability = "default";

            /**
             * @brief queue depth option (only used with Keep_last)
             * @param transient_local: the publisher retains data for late-joining subscribers
             * @param volatile: no data is retained
             * @param default: System default
             */
            std::string durability = "default";

            /**
             * @brief The maximum amount of time expected between subsequent messages posted to the topic
             * @param ms Millisecond timestamp. -1 indicates that this parameter is disabled
             */
            int64_t deadline = -1;

            /**
             * @brief The maximum amount of time between message being published and received without treating the
             * message as stale or expired (expired messages are silently discarded and never actually received).
             * @param ms Millisecond timestamp. -1 indicates that this parameter is disabled
             */
            int64_t lifespan = -1;

            /**
             * @brief How to determine if the publisher is active
             * @param automatic: Automatic (ROS2 will judge based on the time interval between message publishing and
             * receiving)
             * @param manual_by_topic: Publisher needs to declare regularly
             * @param default: System default
             */
            std::string liveliness = "default";

            /**
             * @brief The duration of the active lease period, if the publisher does not declare active beyond this
             * time, it is considered inactive.
             * @param ms Millisecond timestamp. -1 indicates that this parameter is disabled
             */
            int64_t liveliness_lease_duration = -1;
        };

        std::string timeout_executor;

        struct ClientOptions {
            std::string func_name;
            QosOptions qos;
            std::string remapping_rule;
        };
        std::vector<ClientOptions> clients_options;

        struct ServerOptions {
            std::string func_name;
            QosOptions qos;
            std::string remapping_rule;
        };
        std::vector<ServerOptions> servers_options;
    };

public:
    Ros2RpcDriver() = default;
    ~Ros2RpcDriver() override = default;

    std::string_view Name() const noexcept override { return "ros2"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;
    bool IsClientReady(std::string_view module, std::string_view function) const noexcept override;

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const noexcept override;

    void SetServiceCatalog(const runtime::core::service::ServiceCatalog* serviceCatalogPtr) noexcept override
    {
        service_catalog_ptr_ = serviceCatalogPtr;
    }

    bool RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept override;
    bool RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept override;
    void Call(
        const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept override;

    void RegisterGetExecutorFunc(const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

    void SetNodePtr(const std::shared_ptr<rclcpp::Node>& ros2NodePtr) { ros2_node_ptr_ = ros2NodePtr; }

    static std::string GetRemappedFuncName(const std::string& inputString, const std::string& matchingRule,
                                           const std::string& remappingRule);

private:
    static bool CheckRosFunc(std::string_view funcName) { return funcName.starts_with("ros2:"); }

    std::string GetRealRosFuncName(std::string_view funcName, bool encodeName = true)
    {
        auto findItr = funcName.find(':');
        MW_REQUIRE(findItr != std::string::npos, "Input string does not contain delimiter: ':' ");
        auto rawRosFuncName = funcName.substr(findItr + 1);
        std::string rosFuncName = encodeName ? Ros2NameEncode(rawRosFuncName) : std::string(rawRosFuncName);
        return rclcpp::extend_name_with_sub_namespace(rosFuncName, ros2_node_ptr_->get_sub_namespace());
    }

private:
    rclcpp::QoS GetQos(const Options::QosOptions& qosOption);
    template <typename Server, typename ServerMap>
    bool AddServer(ServerMap& serverMap, const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                   const std::string& serverKey, const std::string& remappedFuncName, bool encodeName,
                   const rclcpp::QoS& qos);
    template <typename Client, typename ClientMap>
    bool AddClient(ClientMap& clientMap, const runtime::core::service::ClientFuncWrapper& clientFuncWrapper,
                   const std::string& clientKey, const std::string& remappedFuncName, bool encodeName,
                   const rclcpp::QoS& qos);

private:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    Options options_;
    std::atomic<State> state_ = State::kPreInit;

    const runtime::core::service::ServiceCatalog* service_catalog_ptr_ = nullptr;

    std::function<executor::ExecutorHandle(std::string_view)> get_executor_func_;
    executor::ExecutorHandle timeout_executor_;

    std::shared_ptr<rclcpp::Node> ros2_node_ptr_;

    std::unordered_map<std::string, std::shared_ptr<Ros2AdapterServer>> ros2_adapter_server_map_;
    std::unordered_map<std::string, std::shared_ptr<Ros2AdapterClient>> ros2_adapter_client_map_;

    std::unordered_map<std::string, std::shared_ptr<Ros2AdapterWrapperServer>> ros2_adapter_wrapper_server_map_;
    std::unordered_map<std::string, std::shared_ptr<Ros2AdapterWrapperClient>> ros2_adapter_wrapper_client_map_;
};

} // namespace ibmw::extensions::ros2_extension
