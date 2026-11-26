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

#include "engine/service/service_driver.h"

#include "rclcpp/service.hpp"

namespace ibmw::extensions::ros2_extension {

class Ros2AdapterServer : public rclcpp::ServiceBase {
public:
    Ros2AdapterServer(const std::shared_ptr<rcl_node_t>& nodeHandle,
                      const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                      const std::string& realRos2FuncName, const rclcpp::QoS& qos);
    ~Ros2AdapterServer() override = default;

    std::shared_ptr<void> create_request() override;
    std::shared_ptr<rmw_request_id_t> create_request_header() override;
    void handle_request(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> request) override;

    void Start() { run_flag_.store(true); }
    void Shutdown() { run_flag_.store(false); }

private:
    std::atomic_bool run_flag_ = false;
    const runtime::core::service::ServiceFuncWrapper& service_func_wrapper_;
    std::string real_ros2_func_name_;
};

class Ros2AdapterWrapperServer : public rclcpp::ServiceBase {
public:
    Ros2AdapterWrapperServer(const std::shared_ptr<rcl_node_t>& nodeHandle,
                             const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                             const std::string& realRos2FuncName, const rclcpp::QoS& qos);
    ~Ros2AdapterWrapperServer() override = default;

    std::shared_ptr<void> create_request() override;
    std::shared_ptr<rmw_request_id_t> create_request_header() override;
    void handle_request(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> request) override;

    void Start() { run_flag_.store(true); }
    void Shutdown() { run_flag_.store(false); }

private:
    // Serializes the result of a call and sends it as the wrapper response.
    void SendWrapperResult(ibmw::rpc::Status status, runtime::core::service::ServiceMessageFrame& serviceFrame,
                           const std::string& serializationType,
                           const std::shared_ptr<rmw_request_id_t>& requestHeader);
    void ReturnRspWithStatusCode(const std::shared_ptr<rmw_request_id_t>& requestHeader, uint32_t code);

private:
    std::atomic_bool run_flag_ = false;
    const runtime::core::service::ServiceFuncWrapper& service_func_wrapper_;
    std::string real_ros2_func_name_;
};

} // namespace ibmw::extensions::ros2_extension
