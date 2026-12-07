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

#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_mapping.h"

#include "dma_broker/internal/memory/cann/cann_process_context.h"

#include <cstdint>
#include <utility>

namespace dma_broker {

CannHbmPayloadPoolMapping::CannHbmPayloadPoolMapping(PayloadPoolMappingConfig config,
                                                     std::shared_ptr<CannProcessContext> processContext) noexcept
    : PayloadPoolMapping(config), processContext_(std::move(processContext))
{}

CannHbmPayloadPoolMapping::~CannHbmPayloadPoolMapping() noexcept
{
    Unmap();
}

bool CannHbmPayloadPoolMapping::ConfigIsValid() const noexcept
{
    const auto& info = Config();
    return info.HasValidLayout() && info.payloadMemoryDomain == PayloadMemoryDomain::NPU_HBM &&
           info.sharingMethod == PayloadMemorySharingMethod::CANN_IPC && info.deviceId != INVALID_DEVICE_ID;
}

bool CannHbmPayloadPoolMapping::AccessMatchesConfig(const PayloadPoolAccess& access, std::string& error) const noexcept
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
                    : "CANN HBM payload access does not match mapping configuration";
        return false;
    }
    return true;
}

bool CannHbmPayloadPoolMapping::Map(const PayloadPoolAccess& access, std::string& error) noexcept
{
    if (!ConfigIsValid() || !processContext_ || !processContext_->IsReady() || !AccessMatchesConfig(access, error)) {
        if (error.empty()) {
            error = "CANN HBM payload mapping is not ready to import";
        }
        return false;
    }
    if (IsReady()) {
        const bool same = access_.accessToken == access.accessToken;
        if (!same) {
            error = "CANN HBM mapping is already open with a different access token";
        }
        return same;
    }

    try {
        access_ = access;
    } catch (...) {
        error = "failed to store CANN HBM payload access metadata";
        return false;
    }
    if (!processContext_->ImportPool(access_, deviceBase_, error) || !deviceBase_) {
        access_ = PayloadPoolAccess{};
        deviceBase_ = nullptr;
        return false;
    }
    if (reinterpret_cast<uintptr_t>(deviceBase_) % Config().alignment != 0U) {
        error = "imported CANN HBM address violates the configured alignment";
        Unmap();
        return false;
    }
    return true;
}

void CannHbmPayloadPoolMapping::Unmap() noexcept
{
    if (deviceBase_ && processContext_) {
        processContext_->CloseImportedPool(access_, deviceBase_);
    }
    deviceBase_ = nullptr;
    access_ = PayloadPoolAccess{};
}

bool CannHbmPayloadPoolMapping::IsReady() const noexcept
{
    return ConfigIsValid() && processContext_ && processContext_->IsReady() && deviceBase_ != nullptr;
}

PayloadMemoryInfo CannHbmPayloadPoolMapping::GetPayloadMemoryInfoByChunkId(uint32_t chunkId) const noexcept
{
    const auto& info = Config();
    if (!IsReady() || chunkId >= info.chunkCount) {
        return {};
    }
    const uint64_t offset = static_cast<uint64_t>(chunkId) * info.payloadStrideBytes;
    if (offset > info.poolSizeBytes || info.payloadCapacity > info.poolSizeBytes - offset) {
        return {};
    }
    auto* base = static_cast<uint8_t*>(deviceBase_);
    return PayloadMemoryInfo{base + offset, info.payloadCapacity, info.payloadMemoryDomain, info.deviceId};
}

bool CannHbmPayloadPoolMapping::TryGetChunkIdByPayloadAddress(const void* payload, uint32_t& chunkId) const noexcept
{
    chunkId = INVALID_CHUNK_ID;
    if (!payload || !IsReady()) {
        return false;
    }
    const auto& info = Config();
    const auto address = reinterpret_cast<uintptr_t>(payload);
    const auto base = reinterpret_cast<uintptr_t>(deviceBase_);
    if (address < base) {
        return false;
    }
    const uint64_t delta = static_cast<uint64_t>(address - base);
    if (delta >= info.poolSizeBytes || delta % info.payloadStrideBytes != 0U) {
        return false;
    }
    const uint64_t candidate = delta / info.payloadStrideBytes;
    if (candidate >= info.chunkCount || info.payloadCapacity > info.poolSizeBytes - delta) {
        return false;
    }
    chunkId = static_cast<uint32_t>(candidate);
    return true;
}

} // namespace dma_broker
