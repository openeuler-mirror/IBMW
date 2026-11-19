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

#include "json_rpc_client_module/json_rpc_client_module.h"

#include "json_rpc_client_module/json_rpc_client_module_typesupport.inc.cpp"

namespace my_project {

bool JsonRpcClientModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    service_ref_ = core_.GetService();
    bool ret_compute =
        ibmw::json::rpc::RegisterClientFunc<ComputeRequest, ComputeResponse>(service_ref_, kServiceName, "Compute");
    if (!ret_compute) {
        MW_ERROR("Failed to register client func for {}/Compute", kServiceName);
        return false;
    }

    MW_INFO("JsonRpcClientModule::Setup succeeded.");
    return true;
}

bool JsonRpcClientModule::Run()
{
    running_ = true;
    std::thread([this]() { RpcLoop(); }).detach();
    MW_INFO("JsonRpcClientModule::Run — client loop started.");
    return true;
}

void JsonRpcClientModule::Stop()
{
    running_ = false;
    // Grace period that lets the detached RPC loop observe running_ == false.
    constexpr std::chrono::milliseconds STOP_GRACE_PERIOD{100};
    std::this_thread::sleep_for(STOP_GRACE_PERIOD);
    MW_INFO("JsonRpcClientModule::Stop.");
}

IBMW_TS_RPC_CLIENT_LOOP_IMPL(JsonRpcClientModule)

} // namespace my_project
