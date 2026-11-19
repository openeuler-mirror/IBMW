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

#include "rpc_server_module/rpc_server_module.h"

#include "rpc_server_module/rpc_server_module_typesupport.inc.cpp"

namespace ros2_rpc_demo {

bool RpcServerModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    IBMW_TS_RPC_SERVER_SETUP(core);
    return true;
}

bool RpcServerModule::Run()
{
    MW_INFO("RpcServerModule::Run succeeded.");
    return true;
}

void RpcServerModule::Stop()
{
    MW_INFO("RpcServerModule::Stop succeeded.");
}

IBMW_TS_RPC_SERVER_HANDLER_IMPL(RpcServerModule)

} // namespace ros2_rpc_demo
