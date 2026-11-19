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

using ibmw::protocols::example::GetBarDataReq;
using ibmw::protocols::example::GetBarDataRsp;
using ibmw::protocols::example::GetFooDataReq;
using ibmw::protocols::example::GetFooDataRsp;

namespace my_project {

namespace {
// Pause between two rounds of GetFooData/GetBarData calls.
constexpr std::chrono::seconds ROUND_INTERVAL{2};
} // namespace

bool RpcClientModule::Setup(ibmw::Runtime core)
{
    ctx_ptr_ = std::make_shared<ibmw::context::Context>(core);
    ctx_ptr_->LetMe();

    try {
        // Create timer executor for coroutine scheduling
        time_executor_ = ctx_ptr_->CreateExecutor("time_schedule_executor");

        // Initialize client (connects to ExampleService via local driver)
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

ibmw::co::Task<void> RpcClientModule::RpcLoop()
{
    try {
        MW_INFO("Start RPC loop.");

        uint32_t counter = 0;
        while (ctx_ptr_->Running()) {
            ctx_ptr_->LetMe();

            // --- Call GetFooData ---
            {
                GetFooDataReq req;
                GetFooDataRsp rsp;
                req.msg("hello from template #" + std::to_string(counter));

                auto status = co_await client_.GetFooData.Call(req, rsp);

                // IMPORTANT: With the local RPC driver, ServeInline handlers run on
                // the caller's thread and overwrite the thread-local context to the
                // server's context.  The framework does NOT restore the client's
                // context after the handler returns.  We must call LetMe() here so
                // that subsequent operations (the next Call, MW_INFO, etc.) find the
                // correct context.
                //
                // This is NOT needed with network-based drivers (DDS, gRPC) where
                // the server runs in a different process/thread, but it is always
                // safe to call and costs only one atomic operation (~nanoseconds).
                ctx_ptr_->LetMe();

                if (status.OK()) {
                    MW_INFO("GetFooData OK: rsp.msg='{}', rsp.data.code={}, rsp.data.data='{}'", rsp.msg(),
                            rsp.data().code(), rsp.data().data());
                } else {
                    MW_WARN("GetFooData FAILED: {}", status.ToString());
                }
            }

            // --- Call GetBarData ---
            {
                GetBarDataReq req;
                GetBarDataRsp rsp;
                req.msg("bar request #" + std::to_string(counter));

                ibmw::protocols::example::ExampleBar bar;
                bar.num(static_cast<int32_t>(counter));
                req.data(bar);

                auto status = co_await client_.GetBarData.Call(req, rsp);
                ctx_ptr_->LetMe(); // Same reason as above

                if (status.OK()) {
                    MW_INFO("GetBarData OK: rsp.msg='{}'", rsp.msg());
                } else {
                    MW_WARN("GetBarData FAILED: {}", status.ToString());
                }
            }

            ++counter;

            // Wait 2 seconds before next round
            co_await ibmw::co::ScheduleAfter(ibmw::co::IbmwExecutor(time_executor_), ROUND_INTERVAL);
        }

        MW_INFO("Exit RPC loop.");

    } catch (const std::exception& e) {
        MW_ERROR("RpcLoop failed: {}", e.what());
    }

    co_return;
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

} // namespace my_project
