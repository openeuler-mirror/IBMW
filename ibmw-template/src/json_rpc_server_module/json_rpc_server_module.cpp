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

#include "json_rpc_server_module/json_rpc_server_module.h"

#include "cpp/util/json_rpc_helpers.h"
#include "json_custom_types.h"

namespace my_project {

// ---------------------------------------------------------------------------
// ComputeServiceImpl — uses ibmw::json::rpc::RegisterServiceFunc for
// type-safe handler registration. No void*, no C ABI callbacks.
// ---------------------------------------------------------------------------

class ComputeServiceImpl : public ibmw::rpc::ServiceBase {
public:
    ComputeServiceImpl() : ibmw::rpc::ServiceBase("json", "my_project.ComputeService")
    {
        // Type-safe registration: handler receives typed refs, returns status code
        ibmw::json::rpc::RegisterServiceFunc<ComputeRequest, ComputeResponse>(
            *this, "Compute",
            [this](const ComputeRequest& req, ComputeResponse& rsp) -> uint32_t { return HandleCompute(req, rsp); });
    }

    ~ComputeServiceImpl() override = default;

private:
    uint32_t HandleCompute(const ComputeRequest& req, ComputeResponse& rsp)
    {
        if (req.operation == "add") {
            rsp.result = req.operand_a + req.operand_b;
            rsp.code = 0;
            rsp.msg = "OK";
        } else if (req.operation == "multiply") {
            rsp.result = req.operand_a * req.operand_b;
            rsp.code = 0;
            rsp.msg = "OK";
        } else if (req.operation == "subtract") {
            rsp.result = req.operand_a - req.operand_b;
            rsp.code = 0;
            rsp.msg = "OK";
        } else {
            rsp.result = 0.0;
            rsp.code = 1;
            rsp.msg = "UNKNOWN_OPERATION";
        }
        return 0;
    }
};

// ---------------------------------------------------------------------------
// Module lifecycle
// ---------------------------------------------------------------------------

bool JsonRpcServerModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    service_ = std::make_unique<ComputeServiceImpl>();

    // Register the service on the RPC handle
    auto rpc_handle = core_.GetService();
    bool ret = rpc_handle.RegisterService(service_.get());
    if (!ret) {
        MW_ERROR("Failed to register ComputeService!");
        return false;
    }

    MW_INFO("JsonRpcServerModule::Setup succeeded — ComputeService registered.");
    return true;
}

bool JsonRpcServerModule::Run()
{
    MW_INFO("JsonRpcServerModule::Run — server ready.");
    return true;
}

void JsonRpcServerModule::Stop()
{
    MW_INFO("JsonRpcServerModule::Stop.");
}

} // namespace my_project
