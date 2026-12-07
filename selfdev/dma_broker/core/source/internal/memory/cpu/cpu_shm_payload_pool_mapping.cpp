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

#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_mapping.h"

#include <limits>

namespace dma_broker {

CpuShmPayloadPoolMapping::CpuShmPayloadPoolMapping(PayloadPoolMappingConfig config) noexcept
    : PayloadPoolMapping(config)
{}

bool CpuShmPayloadPoolMapping::ValidateConfig(std::string& error) const noexcept
{
    const auto& info = Config();
    if (!info.HasValidLayout() || info.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM ||
        info.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM ||
        info.poolSizeBytes > std::numeric_limits<size_t>::max()) {
        error = "invalid CPU SHM payload mapping configuration";
        return false;
    }
    return true;
}

bool CpuShmPayloadPoolMapping::AccessMatchesConfig(const PayloadPoolAccess& access, std::string& error) const noexcept
{
    const auto& descriptor = access.descriptor;
    const auto& info = Config();
    const bool matches =
        !access.hasError && access.error.empty() && !access.accessToken.empty() &&
        descriptor.descriptorVersion == PAYLOAD_POOL_DESCRIPTOR_VERSION &&
        descriptor.descriptorId != INVALID_PAYLOAD_POOL_DESCRIPTOR_ID && descriptor.poolId == info.poolId &&
        descriptor.payloadMemoryDomain == info.payloadMemoryDomain && descriptor.sharingMethod == info.sharingMethod &&
        descriptor.deviceId == info.deviceId && descriptor.chunkCount == info.chunkCount &&
        descriptor.alignment == info.alignment && descriptor.payloadCapacity == info.payloadCapacity &&
        descriptor.payloadStrideBytes == info.payloadStrideBytes && descriptor.poolSizeBytes == info.poolSizeBytes;
    if (!matches) {
        error = access.hasError && !access.error.empty()
                    ? access.error
                    : "CPU SHM payload access does not match mapping configuration";
        return false;
    }
    return true;
}

bool CpuShmPayloadPoolMapping::Map(const PayloadPoolAccess& access, std::string& error) noexcept
{
    if (!ValidateConfig(error) || !AccessMatchesConfig(access, error)) {
        return false;
    }
    if (IsReady()) {
        if (segment_.Name() == access.accessToken) {
            return true;
        }
        error = "CPU SHM mapping is already open with a different access token";
        return false;
    }
    const auto& info = Config();
    if (!segment_.Open(access.accessToken, static_cast<size_t>(info.poolSizeBytes))) {
        error = segment_.Error();
        return false;
    }
    if (reinterpret_cast<uintptr_t>(segment_.Data()) % info.alignment != 0U) {
        error = "CPU payload mapping does not satisfy its configured alignment";
        segment_.Close();
        return false;
    }
    return true;
}

void CpuShmPayloadPoolMapping::Unmap() noexcept
{
    segment_.Close();
}

bool CpuShmPayloadPoolMapping::IsReady() const noexcept
{
    return segment_.IsValid();
}

PayloadMemoryInfo CpuShmPayloadPoolMapping::GetPayloadMemoryInfoByChunkId(uint32_t chunkId) const noexcept
{
    const auto& info = Config();
    if (!IsReady() || chunkId >= info.chunkCount) {
        return {};
    }
    const uint64_t offset = static_cast<uint64_t>(chunkId) * info.payloadStrideBytes;
    if (offset > segment_.MappedSize() || info.payloadCapacity > segment_.MappedSize() - static_cast<size_t>(offset)) {
        return {};
    }
    return PayloadMemoryInfo{
        const_cast<uint8_t*>(segment_.Data()) + static_cast<size_t>(offset),
        info.payloadCapacity,
        info.payloadMemoryDomain,
        info.deviceId,
    };
}

bool CpuShmPayloadPoolMapping::TryGetChunkIdByPayloadAddress(const void* payload, uint32_t& chunkId) const noexcept
{
    chunkId = INVALID_CHUNK_ID;
    if (!payload || !IsReady()) {
        return false;
    }

    const auto& info = Config();
    const auto address = reinterpret_cast<uintptr_t>(payload);
    const auto base = reinterpret_cast<uintptr_t>(segment_.Data());
    if (address < base) {
        return false;
    }
    const uint64_t delta = static_cast<uint64_t>(address - base);
    if (delta >= segment_.MappedSize() || delta % info.payloadStrideBytes != 0U) {
        return false;
    }
    const uint64_t candidate = delta / info.payloadStrideBytes;
    if (candidate >= info.chunkCount || info.payloadCapacity > segment_.MappedSize() - static_cast<size_t>(delta)) {
        return false;
    }
    chunkId = static_cast<uint32_t>(candidate);
    return true;
}

} // namespace dma_broker
