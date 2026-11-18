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

#include <cstring>

#include "pkg/pkg_macro.h"
#include "normal_rpc_async_client_module/normal_rpc_async_client_module.h"
#include "normal_rpc_async_server_module/normal_rpc_async_server_module.h"
#include "normal_rpc_co_client_module/normal_rpc_co_client_module.h"
#include "normal_rpc_co_server_module/normal_rpc_co_server_module.h"
#include "normal_rpc_future_client_module/normal_rpc_future_client_module.h"
#include "normal_rpc_sync_client_module/normal_rpc_sync_client_module.h"
#include "normal_rpc_sync_server_module/normal_rpc_sync_server_module.h"

using namespace ibmw::examples::cpp::ros2_rpc;

static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"NormalRpcCoClientModule", []() -> ibmw::Module* {
       return new normal_rpc_co_client_module::NormalRpcCoClientModule();
     }},
    {"NormalRpcCoServerModule", []() -> ibmw::Module* {
       return new normal_rpc_co_server_module::NormalRpcCoServerModule();
     }},
    {"NormalRpcAsyncClientModule", []() -> ibmw::Module* {
       return new normal_rpc_async_client_module::NormalRpcAsyncClientModule();
     }},
    {"NormalRpcAsyncServerModule", []() -> ibmw::Module* {
       return new normal_rpc_async_server_module::NormalRpcAsyncServerModule();
     }},
    {"NormalRpcSyncClientModule", []() -> ibmw::Module* {
       return new normal_rpc_sync_client_module::NormalRpcSyncClientModule();
     }},
    {"NormalRpcSyncServerModule", []() -> ibmw::Module* {
       return new normal_rpc_sync_server_module::NormalRpcSyncServerModule();
     }},
    {"NormalRpcFutureClientModule", []() -> ibmw::Module* {
       return new normal_rpc_future_client_module::NormalRpcFutureClientModule();
     }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
