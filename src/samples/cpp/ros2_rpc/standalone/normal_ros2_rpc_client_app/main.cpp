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

#include <csignal>
#include <cstdlib>
#include <iostream>

#include "engine/engine.h"

#include "cpp/core.h"

#include "RosTestRpc.ibmw_rpc.srv.h"

using namespace ibmw::runtime::core;

namespace {
constexpr int MS_PER_SECOND = 1000;
// Deadline of one RosTestRpc call.
constexpr std::chrono::seconds RPC_TIMEOUT{3};
} // namespace

volatile std::sig_atomic_t g_runFlag = 1;

void SignalHandler(int sig)
{
    if (sig == SIGINT || sig == SIGTERM) {
        g_runFlag = 0;
        return;
    }

    // Any other signal: die from it with the default action (raising it with
    // this handler still installed would only re-enter the handler).
    if (std::signal(sig, SIG_DFL) == SIG_ERR || raise(sig) != 0) {
        std::_Exit(EXIT_FAILURE);
    }
};

void CallUntilStopped(ibmw::Runtime& moduleHandle, example_ros2::srv::RosTestRpcSyncAccess& access, double rpcFrq)
{
    uint32_t count = 0;
    while (g_runFlag) {
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<uint32_t>(MS_PER_SECOND / rpcFrq)));

        count++;
        MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo, "Loop count : {} -------------------------",
               count);

        // call rpc
        example_ros2::srv::RosTestRpc_Request req;
        example_ros2::srv::RosTestRpc_Response rsp;
        req.data = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};

        auto ctxPtr = access.NewContextSharedPtr();
        ctxPtr->SetTimeout(RPC_TIMEOUT);

        MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo, "start new service call. req:\n{}",
               example_ros2::srv::to_yaml(req));

        auto status = access.RosTestRpc(ctxPtr, req, rsp);
        if (status.OK()) {
            MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo,
                   "Client get rpc ret, status: {}, rsp: {}", status.ToString(), example_ros2::srv::to_yaml(rsp));
        } else {
            MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelWarn, "Client get rpc error ret, status: {}",
                   status.ToString());
        }
    }
}

int32_t main(int32_t argc, char** argv)
{
    if (signal(SIGINT, SignalHandler) == SIG_ERR || signal(SIGTERM, SignalHandler) == SIG_ERR) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return -1;
    }

    std::cout << "Ibmw start." << std::endl;

    try {
        Engine core;

        // Initialize
        Engine::Options options;
        if (argc > 1) {
            options.cfg_file_path = argv[1];
        }

        core.Initialize(options);

        // Create Module
        ibmw::Runtime moduleHandle(core.GetModuleBus().CreateModule("NormalRpcSyncClientModule"));

        double rpcFrq = 0.5;

        // Read cfg
        auto filePath = moduleHandle.GetConfigurator().GetConfigFilePath();
        if (!filePath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
            if (cfgNode["rpc_frq"]) {
                rpcFrq = cfgNode["rpc_frq"].as<double>();
            }
        }

        // Get service handle
        auto rpcHandle = moduleHandle.GetService();
        MW_CHECK_LOG_THROW(moduleHandle.GetLogger(), rpcHandle, ibmw::common::util::kLogLevelError,
                           "Get service handle failed.");

        // Register rpc client
        bool ret = example_ros2::srv::RegisterRosTestRpcClientFunc(rpcHandle);
        MW_CHECK_LOG_THROW(moduleHandle.GetLogger(), ret, ibmw::common::util::kLogLevelError,
                           "Register client failed.");

        // Create client access
        example_ros2::srv::RosTestRpcSyncAccess access(rpcHandle);

        // Start
        auto fu = core.AsyncStart();

        // Call RPC Service
        CallUntilStopped(moduleHandle, access, rpcFrq);

        // Shutdown
        core.Shutdown();

        // Wait
        fu.wait();
    } catch (const std::exception& e) {
        std::cout << "Ibmw run with exception and exit. " << e.what() << std::endl;
        return -1;
    }

    std::cout << "Ibmw exit." << std::endl;

    return 0;
}
