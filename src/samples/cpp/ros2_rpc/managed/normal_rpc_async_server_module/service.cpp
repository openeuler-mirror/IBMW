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

#include "normal_rpc_async_server_module/service.h"

#include "normal_rpc_async_server_module/global.h"

namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_async_server_module {

namespace {
// Code returned in every RosTestRpc response of the demo.
constexpr int64_t SAMPLE_RESPONSE_CODE = 123;
} // namespace

void RosTestRpcAsyncServiceImpl::RosTestRpc(ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req,
                                            example_ros2::srv::RosTestRpc_Response& rsp,
                                            std::function<void(ibmw::rpc::Status)>&& callback)
{
    rsp.code = SAMPLE_RESPONSE_CODE;

    MW_INFO("Get new service call. context: {}\n, req:\n{}\nreturn rsp:\n{}", ctx.ToString(),
            example_ros2::srv::to_yaml(req), example_ros2::srv::to_yaml(rsp));

    callback(ibmw::rpc::Status());
}

} // namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_async_server_module
