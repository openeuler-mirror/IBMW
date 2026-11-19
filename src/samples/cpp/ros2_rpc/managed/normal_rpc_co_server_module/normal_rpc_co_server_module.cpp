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

#include "normal_rpc_co_server_module/normal_rpc_co_server_module.h"
#include "normal_rpc_co_server_module/filter.h"
#include "normal_rpc_co_server_module/global.h"

namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_co_server_module {

bool NormalRpcCoServerModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    SetLogger(core_.GetLogger());

    try {
        // Create service
        service_ptr_ = std::make_shared<RosTestRpcServiceImpl>();

        // Register filter
        service_ptr_->RegisterFilter(TimeCostLogServerFilter);

        // Register service
        bool ret = core_.GetService().RegisterService(service_ptr_.get());
        MW_REQUIRE(ret, "Register service failed.");

        MW_INFO("Register service succeeded.");

    } catch (const std::exception& e) {
        MW_ERROR("Init failed, {}", e.what());
        return false;
    }

    MW_INFO("Setup succeeded.");

    return true;
}

bool NormalRpcCoServerModule::Run()
{
    return true;
}

void NormalRpcCoServerModule::Stop() {}

} // namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_co_server_module
