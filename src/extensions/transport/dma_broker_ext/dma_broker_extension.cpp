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

#include "dma_broker_ext/dma_broker_extension.h"

#include "dma_broker_ext/dma_broker_transport_driver.h"
#include "dma_broker_ext/global.h"

namespace ibmw::extensions::dma_broker_extension {

DmaBrokerExtension::DmaBrokerExtension()
{
    SetExtensionLogger(&g_logger);
}

bool DmaBrokerExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());
    if (extensionOptionsNode && !extensionOptionsNode.IsNull() &&
        !(extensionOptionsNode.IsMap() && extensionOptionsNode.size() == 0)) {
        MW_WARN("dma_broker_extension has no options; configure transport.drivers[type=dma_broker].options instead.");
    }

    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kTransport),
        [this] { RegisterDmaBrokerTransportDriver(); });
    return true;
}

void DmaBrokerExtension::OnShutdown() {}

void DmaBrokerExtension::RegisterDmaBrokerTransportDriver()
{
    auto concreteDriver = std::make_unique<DmaBrokerTransportDriver>();
    auto* concretePtr = concreteDriver.get();
    std::unique_ptr<runtime::core::transport::TransportDriver> driverPtr = std::move(concreteDriver);

    // No SerializedTransportCapabilityV2: dma_broker is not offered as a
    // serialized capture/replay provider.
    core_ptr_->GetTransportBus().RegisterTransportDriver(
        std::move(driverPtr),
        runtime::core::transport::TransportDriverCapabilitiesV1{
            .shutdown_v1 = static_cast<runtime::core::transport::TransportShutdownCapabilityV1*>(concretePtr),
            .loaned_pod_registration_v1 =
                static_cast<runtime::core::transport::LoanedPodRegistrationCapabilityV1*>(concretePtr),
            .retained_loan_v1 = static_cast<runtime::core::transport::RetainedLoanCapabilityV1*>(concretePtr)});
}

} // namespace ibmw::extensions::dma_broker_extension

IBMW_EXT_ENTRY_V2(ibmw::extensions::dma_broker_extension::DmaBrokerExtension)
