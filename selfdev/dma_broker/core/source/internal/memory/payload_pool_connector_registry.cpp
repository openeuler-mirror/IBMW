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

#include "dma_broker/internal/memory/payload_pool_connector_registry.h"

#include "dma_broker/internal/memory/payload_transfer_session.h"
#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_connector.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_connector.h"

#include <new>
#include <utility>
#include <vector>

namespace dma_broker {

struct PayloadPoolConnectorRegistry::Impl {
    std::vector<std::unique_ptr<PayloadPoolConnector>> connectors;
    std::string error;

    PayloadPoolConnector* Find(PayloadMemorySharingMethod sharingMethod) noexcept
    {
        for (auto& connector : connectors) {
            if (connector && connector->GetPayloadMemorySharingMethod() == sharingMethod) {
                return connector.get();
            }
        }
        return nullptr;
    }
};

PayloadPoolConnectorRegistry::PayloadPoolConnectorRegistry() noexcept : impl_(new(std::nothrow) Impl)
{
    if (!impl_) {
        return;
    }

    try {
        auto cpu = std::unique_ptr<PayloadPoolConnector>{new (std::nothrow) CpuShmPayloadPoolConnector};
        auto cann = std::unique_ptr<PayloadPoolConnector>{new (std::nothrow) CannHbmPayloadPoolConnector};
        if (!cpu || !cann) {
            impl_->error = "failed to allocate built-in payload pool connectors";
            return;
        }
        impl_->connectors.push_back(std::move(cpu));
        impl_->connectors.push_back(std::move(cann));
    } catch (...) {
        impl_->connectors.clear();
        impl_->error = "exception while creating built-in payload pool connectors";
    }
}

PayloadPoolConnectorRegistry::~PayloadPoolConnectorRegistry() noexcept
{
    DisconnectAll();
}

bool PayloadPoolConnectorRegistry::IsValid() const noexcept
{
    return impl_ && impl_->error.empty();
}

const std::string& PayloadPoolConnectorRegistry::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->error : empty;
}

std::unique_ptr<PayloadPoolMapping> PayloadPoolConnectorRegistry::ConnectPayloadPool(
    PayloadMemorySharingMethod sharingMethod, const PayloadPoolConnectionRequest& request, std::string& error) noexcept
{
    if (!IsValid()) {
        error = impl_ ? impl_->error : "payload pool connector registry is unavailable";
        return {};
    }
    auto* connector = impl_->Find(sharingMethod);
    if (!connector) {
        error = std::string{"no built-in payload pool connector for "} + PayloadMemorySharingMethodName(sharingMethod);
        return {};
    }
    return connector->ConnectPayloadPool(request, error);
}

std::unique_ptr<PayloadTransferSession> PayloadPoolConnectorRegistry::CreatePayloadTransferSession(
    PayloadMemoryDomain payloadMemoryDomain, PayloadMemorySharingMethod sharingMethod, uint32_t deviceId,
    std::string& error) noexcept
{
    if (!IsValid()) {
        error = impl_ ? impl_->error : "payload pool connector registry is unavailable";
        return {};
    }
    auto* connector = impl_->Find(sharingMethod);
    if (!connector) {
        error =
            std::string{"no built-in payload access connector for "} + PayloadMemorySharingMethodName(sharingMethod);
        return {};
    }
    return connector->CreatePayloadTransferSession(payloadMemoryDomain, deviceId, error);
}

void PayloadPoolConnectorRegistry::DisconnectAll() noexcept
{
    if (!impl_) {
        return;
    }
    for (auto& connector : impl_->connectors) {
        if (connector) {
            connector->DisconnectAll();
        }
    }
}

} // namespace dma_broker
