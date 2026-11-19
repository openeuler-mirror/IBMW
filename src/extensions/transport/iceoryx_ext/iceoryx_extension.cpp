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

#include "iceoryx_ext/iceoryx_extension.h"
#include "iceoryx_ext/global.h"
#include "iceoryx_ext/iceoryx_transport_driver.h"
#include <unistd.h>

namespace YAML {
template <>
struct convert<ibmw::extensions::iceoryx_extension::IceoryxExtension::Options> {
    using Options = ibmw::extensions::iceoryx_extension::IceoryxExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["shm_init_size"] = rhs.shm_init_size;
        node["runtime_id"] = rhs.runtime_id;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["shm_init_size"]) {
            rhs.shm_init_size = node["shm_init_size"].as<uint64_t>();
        }

        if (node["runtime_id"].IsDefined()) {
            rhs.runtime_id = node["runtime_id"].as<std::string>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::iceoryx_extension {

IceoryxExtension::IceoryxExtension()
{
    SetExtensionLogger(&g_logger);
}

bool IceoryxExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
    }

    std::string runtimeId = "iceoryx" + std::to_string(getpid());

    if (!options_.runtime_id.empty()) {
        runtimeId = options_.runtime_id;
    }

    iceoryx_bus_.Initialize(options_.shm_init_size, runtimeId);

    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kTransport),
        [this] { RegisterIceoryxTransportDriver(); });

    extensionOptionsNode = options_;

    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void IceoryxExtension::OnShutdown()
{
    stop_flag_ = true;

    iceoryx_bus_.Shutdown();
}

void IceoryxExtension::RegisterIceoryxTransportDriver()
{
    auto concreteDriver = std::make_unique<IceoryxTransportDriver>(iceoryx_bus_);
    auto* concretePtr = concreteDriver.get();
    std::unique_ptr<runtime::core::transport::TransportDriver> iceoryxTransportDriverPtr = std::move(concreteDriver);

    core_ptr_->GetTransportBus().RegisterTransportDriver(
        std::move(iceoryxTransportDriverPtr),
        runtime::core::transport::TransportDriverCapabilitiesV1{
            .shutdown_v1 = static_cast<runtime::core::transport::TransportShutdownCapabilityV1*>(concretePtr),
            .loaned_pod_registration_v1 =
                static_cast<runtime::core::transport::LoanedPodRegistrationCapabilityV1*>(concretePtr),
            .retained_loan_v1 = static_cast<runtime::core::transport::RetainedLoanCapabilityV1*>(concretePtr)},
        runtime::core::transport::SerializedTransportCapabilityV2{
            .capture_mode = runtime::core::transport::SerializedCaptureMode::kCachedSerialized,
            .publish_mode = runtime::core::transport::SerializedPublishMode::kBus,
            .serialization = runtime::core::transport::SerializedFormatSupport::kTypeSupport,
            .schema = runtime::core::transport::SerializedSchemaSupport::kTypeSupportPackage,
            .loan = runtime::core::transport::SerializedLoanSupport::kSharedPayload,
            .callback_thread = runtime::core::transport::SerializedCallbackThread::kTransportManaged,
            .capture_priority = 0,
            .provider_name = Name(),
            .provider_instance_option = "runtime_id"});
}

} // namespace ibmw::extensions::iceoryx_extension

IBMW_EXT_ENTRY(ibmw::extensions::iceoryx_extension::IceoryxExtension)
