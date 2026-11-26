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

#include <memory>
#include <string>

#include "cpp/ibmw_sdk.h"
#include "cpp/co/async_scope.h"

#include "ExampleRpc.ibmw_rpc.dds.h"

namespace ibmw::examples::cpp::context::RpcClientModule {

class RpcClientModule : public ibmw::Module {
public:
    RpcClientModule() = default;
    ~RpcClientModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "RpcClientModule"}; }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    ibmw::logger::LoggerRef GetLogger() const { return ctx_ptr_->GetLogger(); }

    ibmw::co::Task<void> RpcTask();

private:
    std::shared_ptr<ibmw::context::Context> ctx_ptr_;
    ibmw::protocols::example::ExampleServiceCoClient client_;
    ibmw::executor::ExecutorHandle time_executor_;
    ibmw::co::AsyncScope scope_;

    std::string service_name_;
    double rpc_frq_;
};

} // namespace ibmw::examples::cpp::context::RpcClientModule
