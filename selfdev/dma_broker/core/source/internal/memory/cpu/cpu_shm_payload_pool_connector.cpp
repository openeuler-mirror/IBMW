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

#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_connector.h"

#include "dma_broker/internal/mepoo/payload_shm_segment.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_transfer_session.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_mapping.h"

#include <new>

namespace dma_broker {

PayloadMemorySharingMethod CpuShmPayloadPoolConnector::GetPayloadMemorySharingMethod() const noexcept
{
    return PayloadMemorySharingMethod::POSIX_SHM;
}

std::unique_ptr<PayloadPoolMapping> CpuShmPayloadPoolConnector::ConnectPayloadPool(
    const PayloadPoolConnectionRequest& request, std::string& error) noexcept
{
    const auto& config = request.config;
    if (request.controlShmName.empty() || !config.HasValidLayout() || config.poolId >= MAX_POOLS ||
        config.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM ||
        config.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM || config.deviceId != INVALID_DEVICE_ID) {
        error = "invalid CPU SHM payload pool connection request";
        return {};
    }

    try {
        PayloadPoolAccess access{};
        access.descriptor.descriptorVersion = PAYLOAD_POOL_DESCRIPTOR_VERSION;
        access.descriptor.descriptorId = config.poolId + 1U;
        access.descriptor.poolId = config.poolId;
        access.descriptor.payloadMemoryDomain = config.payloadMemoryDomain;
        access.descriptor.sharingMethod = config.sharingMethod;
        access.descriptor.deviceId = config.deviceId;
        access.descriptor.chunkCount = config.chunkCount;
        access.descriptor.alignment = config.alignment;
        access.descriptor.payloadStrideBytes = config.payloadStrideBytes;
        access.descriptor.payloadCapacity = config.payloadCapacity;
        access.descriptor.poolSizeBytes = config.poolSizeBytes;
        access.accessToken = PayloadShmSegment::MakeName(request.controlShmName, config.poolId);

        auto mapping = std::unique_ptr<CpuShmPayloadPoolMapping>{new (std::nothrow) CpuShmPayloadPoolMapping{config}};
        if (!mapping) {
            error = "failed to allocate CPU SHM payload pool mapping";
            return {};
        }
        if (!mapping->Map(access, error)) {
            return {};
        }
        return mapping;
    } catch (...) {
        error = "exception while connecting CPU SHM payload pool";
        return {};
    }
}

std::unique_ptr<PayloadTransferSession> CpuShmPayloadPoolConnector::CreatePayloadTransferSession(
    PayloadMemoryDomain payloadMemoryDomain, uint32_t deviceId, std::string& error) noexcept
{
    if (payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM || deviceId != INVALID_DEVICE_ID) {
        error = "invalid CPU SHM payload transfer session request";
        return {};
    }

    auto session = std::unique_ptr<CpuShmPayloadTransferSession>{new (std::nothrow) CpuShmPayloadTransferSession};
    if (!session) {
        error = "failed to allocate CPU SHM payload transfer session";
    }
    return session;
}

void CpuShmPayloadPoolConnector::DisconnectAll() noexcept {}

} // namespace dma_broker
