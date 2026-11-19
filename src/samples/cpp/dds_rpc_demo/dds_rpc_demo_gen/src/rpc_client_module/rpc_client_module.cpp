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

#include "rpc_client_module/rpc_client_module.h"

#include "cpp/co/ibmw_context.h"
#include "cpp/co/on.h"
#include "cpp/co/schedule.h"
#include "cpp/co/sync_wait.h"

#include "rpc_client_module/rpc_client_module_typesupport.inc.cpp"

namespace dds_rpc_demo {

bool RpcClientModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();

    try {
        time_executor_ = ctx_ptr_->CreateExecutor("time_schedule_executor");
        client_.Init(ctx_ptr_);
        MW_INFO("RpcClientModule::Setup succeeded.");
    } catch (const std::exception& e) {
        MW_ERROR("RpcClientModule::Setup failed: {}", e.what());
        return false;
    }

    return true;
}

bool RpcClientModule::Run()
{
    try {
        auto executor = ibmw::co::IbmwExecutor(time_executor_);
        scope_.spawn(ibmw::co::On(executor, RpcLoop()));
        MW_INFO("RpcClientModule::Run succeeded.");
    } catch (const std::exception& e) {
        MW_ERROR("RpcClientModule::Run failed: {}", e.what());
        return false;
    }
    return true;
}

void RpcClientModule::Stop()
{
    try {
        ctx_ptr_->StopRunning();
        ibmw::co::SyncWait(scope_.complete());
        MW_INFO("RpcClientModule::Stop succeeded.");
    } catch (const std::exception& e) {
        MW_ERROR("RpcClientModule::Stop failed: {}", e.what());
    }
}

IBMW_TS_RPC_CLIENT_LOOP_IMPL(RpcClientModule)

} // namespace dds_rpc_demo
