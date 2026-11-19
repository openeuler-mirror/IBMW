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

#include "cpp/service/rpc_handle.h"
#include "cpp/util/json_rpc_helpers.h"
#include "json_custom_types.h"

namespace my_project {

class JsonRpcServerModule;

class IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl : public ibmw::rpc::ServiceBase {
public:
    explicit IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl(JsonRpcServerModule* owner);

    ~IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl() override = default;

private:
    JsonRpcServerModule* owner_;
};

} // namespace my_project

#define IBMW_TS_RPC_SERVER_SETUP(core_expr)                                                        \
    do {                                                                                           \
        core_ = (core_expr);                                                                       \
        service_ = std::make_unique<IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl>(this); \
        auto rpcHandle = core_.GetService();                                                       \
        bool ret = rpcHandle.RegisterService(service_.get());                                      \
        if (!ret) {                                                                                \
            MW_ERROR("Failed to register ComputeService!");                                        \
            return false;                                                                          \
        }                                                                                          \
        MW_INFO("JsonRpcServerModule::Setup succeeded — ComputeService registered.");              \
    } while (0)

#define IBMW_TS_RPC_SERVER_HANDLER_DECL                                      \
    uint32_t HandleCompute(const ComputeRequest& req, ComputeResponse& rsp); \
    std::unique_ptr<ibmw::rpc::ServiceBase> service_;

#define IBMW_TS_RPC_SERVER_HANDLER_IMPL(name) /* defined in inc.cpp */
