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

// ROS2 RPC demo — Client module.
// Calls example_ros2::srv::RosTestRpc using coroutine-based access.

#pragma once

#include <atomic>
#include <memory>

#include "cpp/co/async_scope.h"
#include "cpp/co/task.h"
#include "cpp/module_base.h"
#include "RosTestRpc.ibmw_rpc.srv.h"

namespace my_project {

class Ros2RpcClientModule : public ibmw::Module {
public:
    Ros2RpcClientModule() = default;
    ~Ros2RpcClientModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "Ros2RpcClientModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::co::Task<void> MainLoop();

    ibmw::Runtime core_;
    ibmw::executor::ExecutorHandle executor_;

    ibmw::co::AsyncScope scope_;
    std::atomic_bool run_flag_{true};

    std::shared_ptr<example_ros2::srv::RosTestRpcCoAccess> access_;
};

} // namespace my_project
