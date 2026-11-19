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

#include <mutex>
#include <unordered_map>

#include "engine/service/service_driver.h"
#include "engine/rpc_client_tool.h"

#include "rclcpp/client.hpp"

namespace ibmw::extensions::ros2_extension {

class Ros2AdapterClient : public rclcpp::ClientBase {
public:
    Ros2AdapterClient(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                      rclcpp::node_interfaces::NodeGraphInterface::SharedPtr nodeGraph,
                      const runtime::core::service::ClientFuncWrapper& clientFuncWrapper,
                      const std::string& realRos2FuncName, const rclcpp::QoS& qos,
                      ibmw::executor::ExecutorHandle timeoutExecutor);
    ~Ros2AdapterClient() override = default;

    std::shared_ptr<void> create_response() override;
    std::shared_ptr<rmw_request_id_t> create_request_header() override;
    void handle_response(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> response) override;

    void Call(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr);

    void Start() { run_flag_.store(true); }
    void Shutdown() { run_flag_.store(false); }

private:
    std::atomic_bool run_flag_ = false;
    const runtime::core::service::ClientFuncWrapper& client_func_wrapper_;
    std::string real_ros2_func_name_;

    pthread_mutex_t rpc_client_mutex_;
    runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>> client_tool_;
};

class Ros2AdapterWrapperClient : public rclcpp::ClientBase {
public:
    Ros2AdapterWrapperClient(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                             rclcpp::node_interfaces::NodeGraphInterface::SharedPtr nodeGraph,
                             const runtime::core::service::ClientFuncWrapper& clientFuncWrapper,
                             const std::string& realRos2FuncName, const rclcpp::QoS& qos,
                             ibmw::executor::ExecutorHandle timeoutExecutor);
    ~Ros2AdapterWrapperClient() override = default;

    std::shared_ptr<void> create_response() override;
    std::shared_ptr<rmw_request_id_t> create_request_header() override;
    void handle_response(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> response) override;

    void Call(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr);

    void Start() { run_flag_.store(true); }
    void Shutdown() { run_flag_.store(false); }

private:
    std::atomic_bool run_flag_ = false;
    const runtime::core::service::ClientFuncWrapper& client_func_wrapper_;
    std::string real_ros2_func_name_;

    pthread_mutex_t rpc_client_mutex_;
    runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>> client_tool_;
};

} // namespace ibmw::extensions::ros2_extension
