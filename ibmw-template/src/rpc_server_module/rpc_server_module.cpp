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

using ibmw::protocols::example::GetBarDataReq;
using ibmw::protocols::example::GetBarDataRsp;
using ibmw::protocols::example::GetFooDataReq;
using ibmw::protocols::example::GetFooDataRsp;

namespace my_project {

namespace {
// Sample code carried in the ExampleFoo of every GetFooData response.
constexpr uint32_t SAMPLE_FOO_CODE = 42;
} // namespace

bool RpcServerModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();

    try {
        // Create the server resource holder for ExampleService
        auto server_handle = ctx_ptr_->CreateServer<ibmw::protocols::example::ExampleServiceCoServer>();

        // Register GetFooData handler (inline — runs on the caller's thread)
        server_handle->GetFooData.ServeInline(
            [this](ibmw::rpc::ContextRef ctx, const GetFooDataReq& req, GetFooDataRsp& rsp) {
                MW_INFO("GetFooData called, req.msg='{}'", req.msg());

                rsp.code(0);
                rsp.msg("echo " + req.msg());

                ibmw::protocols::example::ExampleFoo foo;
                foo.code(SAMPLE_FOO_CODE);
                foo.data("sample data");
                rsp.data(foo);

                return ibmw::rpc::Status(); // OK
            });

        // Register GetBarData handler (inline)
        server_handle->GetBarData.ServeInline(
            [this](ibmw::rpc::ContextRef ctx, const GetBarDataReq& req, GetBarDataRsp& rsp) {
                MW_INFO("GetBarData called, req.msg='{}', req.data.num={}", req.msg(), req.data().num());

                rsp.code(0);
                rsp.msg("echo " + req.msg());

                return ibmw::rpc::Status(); // OK
            });

        MW_INFO("RpcServerModule::Setup succeeded.");

    } catch (const std::exception& e) {
        MW_ERROR("RpcServerModule::Setup failed: {}", e.what());
        return false;
    }

    return true;
}

bool RpcServerModule::Run()
{
    ctx_ptr_->LetMe();
    MW_INFO("RpcServerModule::Run succeeded.");
    return true;
}

void RpcServerModule::Stop()
{
    try {
        ctx_ptr_->StopRunning();
        MW_INFO("RpcServerModule::Stop succeeded.");
    } catch (const std::exception& e) {
        MW_ERROR("RpcServerModule::Stop failed: {}", e.what());
    }
}

} // namespace my_project
