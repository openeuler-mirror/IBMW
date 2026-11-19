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

#include "time_manipulator_ext/time_manipulator_extension.h"

#include "cpp/service/rpc_handle.h"
#include "engine/engine.h"
#include "time_manipulator_ext/global.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::time_manipulator_extension::TimeManipulatorExtension::Options> {
    using Options = ibmw::extensions::time_manipulator_extension::TimeManipulatorExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["service_name"] = rhs.service_name;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["service_name"]) {
            rhs.service_name = node["service_name"].as<std::string>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::time_manipulator_extension {

TimeManipulatorExtension::TimeManipulatorExtension()
{
    SetExtensionLogger(&g_logger);
}

bool TimeManipulatorExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
    }

    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kExecutor),
        [this] { RegisterTimeManipulatorExecutor(); });

    core_ptr_->RegisterHook(runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kModule),
                            [this] { RegisterRpcService(); });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void TimeManipulatorExtension::OnShutdown() {}

void TimeManipulatorExtension::RegisterTimeManipulatorExecutor()
{
    core_ptr_->GetExecutorBus().RegisterExecutorGenFunc(
        "time_manipulator", [this]() -> std::unique_ptr<ibmw::runtime::core::executor::ExecutorBase> {
            auto ptr = std::make_unique<TimeManipulatorExecutor>();
            ptr->RegisterGetExecutorFunc([this](std::string_view executorName) -> ibmw::executor::ExecutorHandle {
                return core_ptr_->GetExecutorBus().GetExecutor(executorName);
            });
            return ptr;
        });
}

void TimeManipulatorExtension::RegisterRpcService()
{
    service_ptr_ = std::make_unique<TimeManipulatorServiceImpl>();

    if (!options_.service_name.empty()) {
        service_ptr_->SetServiceName(options_.service_name);
    }

    const auto& executorVec = core_ptr_->GetExecutorBus().GetAllExecutors();

    for (const auto& itr : executorVec) {
        if (itr->Type() == "time_manipulator") {
            auto* ptr = dynamic_cast<TimeManipulatorExecutor*>(itr.get());
            if (ptr) {
                service_ptr_->RegisterTimeManipulatorExecutor(ptr);
            } else {
                MW_ERROR("Invalid executor pointer");
            }
        }
    }

    auto serviceRef = ibmw::rpc::ServiceRef(core_ptr_->GetServiceDispatcher().GetRpcAccess().NativeHandle());

    bool ret = serviceRef.RegisterService(service_ptr_.get());
    MW_CHECK_ERROR(ret, "Register service failed.");
}

} // namespace ibmw::extensions::time_manipulator_extension

IBMW_EXT_ENTRY(ibmw::extensions::time_manipulator_extension::TimeManipulatorExtension)
