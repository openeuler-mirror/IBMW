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

// JSON RPC demo — Server module.
// Implements a "ComputeService" with a single "Compute" RPC method.
// Uses ibmw::rpc::ServiceBase + JSON type support (no IDL/code-gen).

#pragma once

#include <memory>

#include "cpp/module_base.h"
#include "cpp/service/rpc_handle.h"

namespace my_project {

class JsonRpcServerModule : public ibmw::Module {
public:
    JsonRpcServerModule() = default;
    ~JsonRpcServerModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "JsonRpcServerModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;
    // Use base class pointer — ComputeServiceImpl defined in .cpp
    std::unique_ptr<ibmw::rpc::ServiceBase> service_;
};

} // namespace my_project
