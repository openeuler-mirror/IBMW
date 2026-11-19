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

namespace ros2_rpc_demo {

template <typename ServerT>
inline ibmw::rpc::Status _ibmw_ros2_rpc_server_marshalling_helper_ros_test_rpc(
    ServerT* self, ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req,
    example_ros2::srv::RosTestRpc_Response& rsp)
{
    (void)self;
    (void)ctx;
    (void)req;
    (void)rsp;
    // IBMW_RPC_SERVER_HANDLER_BODY_ROS_TEST_RPC_BEGIN
    MW_INFO("RosTestRpc request with {} data bytes", req.data.size());
    rsp.code = static_cast<int64_t>(req.data.size());
    return ibmw::rpc::Status();
    // IBMW_RPC_SERVER_HANDLER_BODY_ROS_TEST_RPC_END
}

ibmw::rpc::Status IbmwRos2RpcServerRpcServerModuleRosTestRpcSyncServiceImpl::RosTestRpc(
    ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req,
    example_ros2::srv::RosTestRpc_Response& rsp)
{
    return owner_->HandleRosTestRpc(ctx, req, rsp);
}

bool RpcServerModule::SetupRpcServer()
{
    try {
        service_ptr_ = std::make_shared<IbmwRos2RpcServerRpcServerModuleRosTestRpcSyncServiceImpl>(this);
        bool ret = core_.GetService().RegisterService(service_ptr_.get());
        MW_REQUIRE(ret, "Register ROS2 RPC service failed.");
        MW_INFO("Register service succeeded.");
    } catch (const std::exception& e) {
        MW_ERROR("Setup failed: {}", e.what());
        return false;
    }
    return true;
}

ibmw::rpc::Status RpcServerModule::HandleRosTestRpc(ibmw::rpc::ContextRef ctx,
                                                    const example_ros2::srv::RosTestRpc_Request& req,
                                                    example_ros2::srv::RosTestRpc_Response& rsp)
{
    return _ibmw_ros2_rpc_server_marshalling_helper_ros_test_rpc(this, ctx, req, rsp);
}

} // namespace ros2_rpc_demo
