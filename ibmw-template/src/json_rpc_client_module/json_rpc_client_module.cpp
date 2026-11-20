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

#include <chrono>
#include <thread>

#include "cpp/util/json_rpc_helpers.h"
#include "json_custom_types.h"

namespace my_project {

namespace {
// Grace period that lets the detached RPC loop observe running_ == false.
constexpr std::chrono::milliseconds STOP_GRACE_PERIOD{100};
// Pause between two RPC calls of the demo loop.
constexpr std::chrono::milliseconds CALL_INTERVAL{500};
} // namespace

// Service and function naming constants
static constexpr const char* SERVICE_NAME = "my_project.ComputeService";
static constexpr const char* FUNC_NAME = "Compute";

bool JsonRpcClientModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    service_ref_ = core_.GetService();

    // One-line typed client registration — no manual GetFullFuncName, no
    // manual GetJsonMessageTypeSupport
    bool ret =
        ibmw::json::rpc::RegisterClientFunc<ComputeRequest, ComputeResponse>(service_ref_, SERVICE_NAME, FUNC_NAME);
    if (!ret) {
        MW_ERROR("Failed to register client func for {}/{}", SERVICE_NAME, FUNC_NAME);
        return false;
    }

    MW_INFO("JsonRpcClientModule::Setup succeeded — client registered for {}/{}.", SERVICE_NAME, FUNC_NAME);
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
    std::this_thread::sleep_for(STOP_GRACE_PERIOD);
    MW_INFO("JsonRpcClientModule::Stop.");
}

void JsonRpcClientModule::RpcLoop()
{
    // Test data: pairs of (operation, a, b)
    struct TestCase {
        const char* op;
        double a;
        double b;
    };

    static constexpr TestCase kTestCases[] = {
        {"add", 10.0, 25.5},
        {"multiply", 3.0, 7.0},
        {"subtract", 100.0, 42.0},
        {"unknown_op", 1.0, 2.0},
    };

    uint32_t round = 0;

    while (running_) {
        for (const auto& tc : kTestCases) {
            if (!running_) {
                break;
            }

            ComputeRequest req;
            req.operation = tc.op;
            req.operand_a = tc.a;
            req.operand_b = tc.b;

            ComputeResponse rsp;

            // One-line typed synchronous call — no manual Context, no promise/future,
            // no void*, no GetFullFuncName
            auto status =
                ibmw::json::rpc::Call<ComputeRequest, ComputeResponse>(service_ref_, SERVICE_NAME, FUNC_NAME, req, rsp);

            MW_INFO("[Round {}] Compute({}, {:.1f}, {:.1f}) => code={}, msg='{}', result={:.1f}, status={}", round,
                    req.operation, req.operand_a, req.operand_b, rsp.code, rsp.msg, rsp.result, status.Code());

            std::this_thread::sleep_for(CALL_INTERVAL);
        }

        ++round;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace my_project
