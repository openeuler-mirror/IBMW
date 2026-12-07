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

#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_connector.h"

#include "dma_broker/internal/memory/cann/cann_hbm_payload_transfer_session.h"
#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_mapping.h"
#include "dma_broker/internal/memory/cann/cann_process_context.h"
#include "dma_broker/runtime/runtime.h"

#include <new>

namespace dma_broker {
namespace {
PayloadPoolMappingConfig MappingConfigFromDescriptor(const PayloadPoolDescriptor& descriptor) noexcept
{
    PayloadPoolMappingConfig config{};
    config.poolId = descriptor.poolId;
    config.payloadMemoryDomain = descriptor.payloadMemoryDomain;
    config.sharingMethod = descriptor.sharingMethod;
    config.deviceId = descriptor.deviceId;
    config.chunkCount = descriptor.chunkCount;
    config.alignment = descriptor.alignment;
    config.payloadCapacity = descriptor.payloadCapacity;
    config.payloadStrideBytes = descriptor.payloadStrideBytes;
    config.poolSizeBytes = descriptor.poolSizeBytes;
    return config;
}
} // namespace

PayloadMemorySharingMethod CannHbmPayloadPoolConnector::GetPayloadMemorySharingMethod() const noexcept
{
    return PayloadMemorySharingMethod::CANN_IPC;
}

std::shared_ptr<CannProcessContext> CannHbmPayloadPoolConnector::FindContext(uint32_t deviceId) const noexcept
{
    for (const auto& entry : contexts_) {
        if (entry.context && entry.deviceId == deviceId) {
            return entry.context;
        }
    }
    return {};
}

std::shared_ptr<CannProcessContext> CannHbmPayloadPoolConnector::FindOrCreateContext(uint32_t deviceId,
                                                                                     std::string& error) noexcept
{
    if (auto existing = FindContext(deviceId)) {
        return existing;
    }

    for (auto& entry : contexts_) {
        if (entry.context) {
            continue;
        }

        std::shared_ptr<CannProcessContext> context;
        try {
            context = std::make_shared<CannProcessContext>();
        } catch (...) {
            error = "failed to allocate CANN process context";
            return {};
        }
        if (!context->Initialize(deviceId, error)) {
            return {};
        }
        entry.deviceId = deviceId;
        entry.context = context;
        return context;
    }

    error = "no CANN process context slot is available";
    return {};
}

std::unique_ptr<PayloadPoolMapping> CannHbmPayloadPoolConnector::ConnectPayloadPool(
    const PayloadPoolConnectionRequest& request, std::string& error) noexcept
{
    const auto& requested = request.config;
    if (!request.runtime || requested.poolId == INVALID_POOL_ID || requested.poolId >= MAX_POOLS ||
        requested.payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM ||
        requested.sharingMethod != PayloadMemorySharingMethod::CANN_IPC || requested.deviceId == INVALID_DEVICE_ID) {
        error = "invalid CANN HBM payload pool connection request";
        return {};
    }

    try {
        auto context = FindOrCreateContext(requested.deviceId, error);
        if (!context) {
            return {};
        }

        int32_t importerPid = 0;
        if (!context->ImporterProcessId(importerPid, error)) {
            return {};
        }
        const auto access = request.runtime->GetPayloadPoolAccess(requested.poolId, importerPid);
        if (access.hasError) {
            error = access.error;
            return {};
        }

        const auto& descriptor = access.descriptor;
        if (descriptor.poolId != requested.poolId || descriptor.payloadMemoryDomain != requested.payloadMemoryDomain ||
            descriptor.sharingMethod != requested.sharingMethod || descriptor.deviceId != requested.deviceId) {
            error = "broker returned CANN HBM metadata that does not match registration";
            return {};
        }

        const auto config = MappingConfigFromDescriptor(descriptor);
        if (!config.HasValidLayout()) {
            error = "broker returned an invalid CANN HBM payload pool layout";
            return {};
        }

        auto mapping =
            std::unique_ptr<CannHbmPayloadPoolMapping>{new (std::nothrow) CannHbmPayloadPoolMapping{config, context}};
        if (!mapping) {
            error = "failed to allocate CANN HBM payload pool mapping";
            return {};
        }
        if (!mapping->Map(access, error)) {
            return {};
        }
        return mapping;
    } catch (...) {
        error = "exception while connecting CANN HBM payload pool";
        return {};
    }
}

std::unique_ptr<PayloadTransferSession> CannHbmPayloadPoolConnector::CreatePayloadTransferSession(
    PayloadMemoryDomain payloadMemoryDomain, uint32_t deviceId, std::string& error) noexcept
{
    if (payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM || deviceId == INVALID_DEVICE_ID) {
        error = "invalid CANN HBM payload transfer session request";
        return {};
    }

    auto context = FindContext(deviceId);
    if (!context) {
        error = "CANN HBM payload pool is not connected for this process";
        return {};
    }

    auto session = std::unique_ptr<CannHbmPayloadTransferSession>{new (std::nothrow)
                                                                      CannHbmPayloadTransferSession{context, deviceId}};
    if (!session) {
        error = "failed to allocate CANN HBM payload transfer session";
        return {};
    }
    if (!session->IsValid()) {
        error = session->Error();
        return {};
    }
    return session;
}

void CannHbmPayloadPoolConnector::DisconnectAll() noexcept
{
    for (auto& entry : contexts_) {
        entry.context.reset();
        entry.deviceId = INVALID_DEVICE_ID;
    }
}

} // namespace dma_broker
