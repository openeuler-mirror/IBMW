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

#include <memory>

#include "RosTestRpc.ibmw_rpc.srv.h"

namespace my_project {

class Ros2RpcServerModule;

class IbmwRos2RpcServerRos2RpcServerModuleRosTestRpcSyncServiceImpl : public example_ros2::srv::RosTestRpcSyncService {
public:
    explicit IbmwRos2RpcServerRos2RpcServerModuleRosTestRpcSyncServiceImpl(Ros2RpcServerModule* owner) : owner_(owner)
    {}
    ~IbmwRos2RpcServerRos2RpcServerModuleRosTestRpcSyncServiceImpl() override = default;

    ibmw::rpc::Status RosTestRpc(ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req,
                                 example_ros2::srv::RosTestRpc_Response& rsp) override;

private:
    Ros2RpcServerModule* owner_;
};

} // namespace my_project

#define IBMW_TS_RPC_SERVER_SETUP(core_expr)                                                                       \
    do {                                                                                                          \
        core_ = (core_expr);                                                                                      \
        try {                                                                                                     \
            service_ptr_ = std::make_shared<IbmwRos2RpcServerRos2RpcServerModuleRosTestRpcSyncServiceImpl>(this); \
            bool ret = core_.GetService().RegisterService(service_ptr_.get());                                    \
            MW_REQUIRE(ret, "Register ROS2 RPC service failed.");                                                 \
            MW_INFO("Register service succeeded.");                                                               \
        } catch (const std::exception& e) {                                                                       \
            MW_ERROR("Setup failed: {}", e.what());                                                               \
            return false;                                                                                         \
        }                                                                                                         \
    } while (0)

#define IBMW_TS_RPC_SERVER_HANDLER_DECL                                                                             \
    ibmw::rpc::Status HandleRosTestRpc(ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req, \
                                       example_ros2::srv::RosTestRpc_Response& rsp);                                \
    std::shared_ptr<IbmwRos2RpcServerRos2RpcServerModuleRosTestRpcSyncServiceImpl> service_ptr_;

#define IBMW_TS_RPC_SERVER_HANDLER_IMPL(name) /* defined in inc.cpp */
