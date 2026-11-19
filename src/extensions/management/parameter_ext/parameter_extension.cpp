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

#include "parameter_ext/parameter_extension.h"

#include "cpp/service/rpc_handle.h"
#include "engine/engine.h"
#include "parameter_ext/global.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::parameter_extension::ParameterExtension::Options> {
    using Options = ibmw::extensions::parameter_extension::ParameterExtension::Options;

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

namespace ibmw::extensions::parameter_extension {

ParameterExtension::ParameterExtension()
{
    SetExtensionLogger(&g_logger);
}

bool ParameterExtension::OnInit(runtime::core::Engine* core_ptr)
{
    YAML::Node extension_options_node = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extension_options_node && !extension_options_node.IsNull()) {
        options_ = extension_options_node.as<Options>();
    }

    core_ptr_->RegisterHook(runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kModule),
                            [this] { RegisterRpcService(); });

    extension_options_node = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extension_options_node);

    return true;
}

void ParameterExtension::OnShutdown() {}

void ParameterExtension::RegisterRpcService()
{
    service_ptr_ = std::make_unique<ParameterServiceImpl>();

    if (!options_.service_name.empty()) {
        service_ptr_->SetServiceName(options_.service_name);
    }

    service_ptr_->SetParameterStore(&(core_ptr_->GetParameterStore()));

    auto service_ref = ibmw::rpc::ServiceRef(core_ptr_->GetServiceDispatcher().GetRpcAccess().NativeHandle());

    bool ret = service_ref.RegisterService(service_ptr_.get());
    MW_CHECK_ERROR(ret, "Register service failed.");
}

} // namespace ibmw::extensions::parameter_extension

IBMW_EXT_ENTRY(ibmw::extensions::parameter_extension::ParameterExtension)
