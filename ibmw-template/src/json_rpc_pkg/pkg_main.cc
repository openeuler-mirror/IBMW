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

// Pkg-mode entry point for JSON RPC demo.
// Registers both JsonRpcServerModule and JsonRpcClientModule.

#include "pkg/pkg_macro.h"

#include "json_rpc_server_module/json_rpc_server_module.h"
#include "json_rpc_client_module/json_rpc_client_module.h"

static std::tuple<std::string_view, std::function<ibmw::Module*()>>
    ibmw_module_register_array[]{
        {"JsonRpcServerModule", []() -> ibmw::Module* {
           return new my_project::JsonRpcServerModule();
         }},
        {"JsonRpcClientModule", []() -> ibmw::Module* {
           return new my_project::JsonRpcClientModule();
         }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
