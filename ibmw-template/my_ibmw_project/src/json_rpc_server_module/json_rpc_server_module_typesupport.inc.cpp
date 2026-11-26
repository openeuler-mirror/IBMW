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

namespace my_project {

IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl::IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl(
    JsonRpcServerModule* owner)
    : ibmw::rpc::ServiceBase("json", "my_project.ComputeService"), owner_(owner)
{
    ibmw::json::rpc::RegisterServiceFunc<ComputeRequest, ComputeResponse>(
        *this, "Compute", [this](const ComputeRequest& req, ComputeResponse& rsp) -> uint32_t {
            return owner_->HandleCompute(req, rsp);
        });
}

bool JsonRpcServerModule::SetupRpcServer()
{
    service_ = std::make_unique<IbmwJsonRpcServerJsonRpcServerModuleComputeServiceImpl>(this);
    auto rpcHandle = core_.GetService();
    bool ret = rpcHandle.RegisterService(service_.get());
    if (!ret) {
        MW_ERROR("Failed to register ComputeService!");
        return false;
    }
    MW_INFO("JsonRpcServerModule::Setup succeeded — ComputeService registered.");
    return true;
}

uint32_t JsonRpcServerModule::HandleCompute(const ComputeRequest& req, ComputeResponse& rsp)
{
    (void)req;
    (void)rsp;
    // IBMW_RPC_SERVER_HANDLER_BODY_COMPUTE_BEGIN
    rsp.code = 0;
    rsp.msg = "OK";
    if (req.operation == "add") {
        rsp.result = req.operand_a + req.operand_b;
    } else if (req.operation == "multiply") {
        rsp.result = req.operand_a * req.operand_b;
    } else if (req.operation == "subtract") {
        rsp.result = req.operand_a - req.operand_b;
    } else {
        rsp.result = 0.0;
        rsp.code = 1;
        rsp.msg = "UNKNOWN_OPERATION";
    }
    return 0;
    // IBMW_RPC_SERVER_HANDLER_BODY_COMPUTE_END
    return 0;
}

} // namespace my_project
