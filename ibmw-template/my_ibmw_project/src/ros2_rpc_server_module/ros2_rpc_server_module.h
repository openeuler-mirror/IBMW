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

#include "cpp/module_base.h"
#include "ros2_rpc_server_module_typesupport.inc.h"

namespace ibmw::context {
class Context;
}

namespace my_project {

class Ros2RpcServerModule : public ibmw::Module {
public:
    Ros2RpcServerModule() = default;
    ~Ros2RpcServerModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "Ros2RpcServerModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

    IBMW_TS_RPC_SERVER_HANDLER_DECL;

private:
    // Defined in the typesupport inc.cpp: registers the service on core_.
    bool SetupRpcServer();
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;
    std::shared_ptr<ibmw::context::Context> ctx_ptr_;
};

} // namespace my_project
