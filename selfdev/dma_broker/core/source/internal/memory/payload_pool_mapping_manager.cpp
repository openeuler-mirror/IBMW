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

#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"

#include "dma_broker/internal/memory/payload_transfer_session.h"
#include "dma_broker/internal/memory/payload_pool_connector_registry.h"
#include "dma_broker/runtime/runtime.h"

#include <new>
#include <utility>

namespace dma_broker {
namespace {
bool RegistrationMatchesMapping(const PayloadPoolMappingConfig& config, const RegistrationResult& registration,
                                std::string& error) noexcept
{
    const bool same = config.poolId == registration.poolId &&
                      config.payloadMemoryDomain == registration.payloadMemoryDomain &&
                      config.sharingMethod == registration.sharingMethod && config.deviceId == registration.deviceId;
    if (!same) {
        error = "payload pool id is already mapped with different metadata";
    }
    return same;
}

PayloadPoolConnectionRequest MakePoolImportRequest(Runtime& runtime, const RegistrationResult& registration)
{
    PayloadPoolConnectionRequest request{};
    request.runtime = &runtime;
    request.controlShmName = registration.shmName;
    request.config.poolId = registration.poolId;
    request.config.payloadMemoryDomain = registration.payloadMemoryDomain;
    request.config.sharingMethod = registration.sharingMethod;
    request.config.deviceId = registration.deviceId;
    return request;
}
} // namespace

PayloadPoolMappingManager::PayloadPoolMappingManager() noexcept
    : connectorRegistry_(new(std::nothrow) PayloadPoolConnectorRegistry)
{
    for (auto& mapping : readyMappings_) {
        mapping.store(nullptr, std::memory_order_relaxed);
    }
}

PayloadPoolMappingManager::~PayloadPoolMappingManager() noexcept
{
    UnmapAll();
}

bool PayloadPoolMappingManager::SameConfig(const PayloadPoolMappingConfig& lhs,
                                           const PayloadPoolMappingConfig& rhs) noexcept
{
    return lhs.poolId == rhs.poolId && lhs.payloadMemoryDomain == rhs.payloadMemoryDomain &&
           lhs.sharingMethod == rhs.sharingMethod && lhs.deviceId == rhs.deviceId && lhs.chunkCount == rhs.chunkCount &&
           lhs.alignment == rhs.alignment && lhs.payloadCapacity == rhs.payloadCapacity &&
           lhs.payloadStrideBytes == rhs.payloadStrideBytes && lhs.poolSizeBytes == rhs.poolSizeBytes;
}

bool PayloadPoolMappingManager::BindControlSegment(const std::string& controlShmName, std::string& error) noexcept
{
    if (controlShmName.empty()) {
        error = "payload pool mapping manager requires a control SHM name";
        return false;
    }
    if (controlShmName_.empty()) {
        try {
            controlShmName_ = controlShmName;
        } catch (...) {
            error = "failed to store payload mapping control SHM name";
            return false;
        }
        return true;
    }
    if (controlShmName_ != controlShmName) {
        error = "one PayloadPoolMappingManager cannot serve different broker control segments";
        return false;
    }
    return true;
}

bool PayloadPoolMappingManager::InstallMapping(std::unique_ptr<PayloadPoolMapping> mapping, std::string& error) noexcept
{
    if (!mapping || !mapping->IsReady()) {
        error = "payload pool connector returned an invalid mapping";
        return false;
    }

    const auto& config = mapping->Config();
    if (!config.HasValidLayout() || config.poolId >= MAX_POOLS) {
        error = "payload pool connector returned an invalid mapping layout";
        return false;
    }

    if (auto* existing = readyMappings_[config.poolId].load(std::memory_order_acquire)) {
        const bool same = SameConfig(existing->Config(), config);
        if (!same) {
            error = "payload pool id is already mapped with different metadata";
        }
        mapping->Unmap();
        return same;
    }

    auto* ready = mapping.get();
    ownedMappings_[config.poolId] = std::move(mapping);
    readyMappings_[config.poolId].store(ready, std::memory_order_release);
    return true;
}

bool PayloadPoolMappingManager::EnsureCpuPoolMapped(const std::string& controlShmName,
                                                    const PayloadPoolMappingConfig& config, std::string& error) noexcept
{
    if (!config.HasValidLayout() || config.poolId >= MAX_POOLS ||
        config.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM ||
        config.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM || config.deviceId != INVALID_DEVICE_ID) {
        error = "invalid CPU SHM mapping request";
        return false;
    }

    try {
        std::lock_guard<std::mutex> lock(setupMutex_);
        if (!BindControlSegment(controlShmName, error)) {
            return false;
        }
        if (auto* existing = readyMappings_[config.poolId].load(std::memory_order_acquire)) {
            const bool same = SameConfig(existing->Config(), config);
            if (!same) {
                error = "CPU payload pool id is already mapped with different metadata";
            }
            return same;
        }
        if (!connectorRegistry_ || !connectorRegistry_->IsValid()) {
            error = connectorRegistry_ ? connectorRegistry_->Error() : "payload pool connector registry is unavailable";
            return false;
        }

        PayloadPoolConnectionRequest request{};
        request.controlShmName = controlShmName;
        request.config = config;
        auto mapping = connectorRegistry_->ConnectPayloadPool(config.sharingMethod, request, error);
        return mapping && InstallMapping(std::move(mapping), error);
    } catch (...) {
        error = "exception while creating CPU SHM payload pool mapping";
        return false;
    }
}

bool PayloadPoolMappingManager::EnsurePoolMapped(Runtime& runtime, const RegistrationResult& registration,
                                                 std::string& error) noexcept
{
    if (registration.hasError) {
        error = registration.error;
        return false;
    }
    if (registration.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM) {
        if (registration.poolId == INVALID_POOL_ID) {
            return true;
        }
        const auto* existing = GetPoolMapping(registration.poolId);
        if (!existing) {
            error = "registered CPU payload pool has not been mapped";
            return false;
        }
        return true;
    }
    if (registration.poolId == INVALID_POOL_ID || registration.poolId >= MAX_POOLS ||
        registration.sharingMethod == PayloadMemorySharingMethod::NONE) {
        error = "registration does not describe a supported payload pool";
        return false;
    }

    try {
        std::lock_guard<std::mutex> lock(setupMutex_);
        if (!BindControlSegment(registration.shmName, error)) {
            return false;
        }
        if (auto* existing = readyMappings_[registration.poolId].load(std::memory_order_acquire)) {
            return RegistrationMatchesMapping(existing->Config(), registration, error);
        }
        if (!connectorRegistry_ || !connectorRegistry_->IsValid()) {
            error = connectorRegistry_ ? connectorRegistry_->Error() : "payload pool connector registry is unavailable";
            return false;
        }

        const auto request = MakePoolImportRequest(runtime, registration);

        auto mapping = connectorRegistry_->ConnectPayloadPool(registration.sharingMethod, request, error);
        return mapping && InstallMapping(std::move(mapping), error);
    } catch (...) {
        error = "exception while importing payload pool";
        return false;
    }
}

PayloadPoolMapping* PayloadPoolMappingManager::GetPoolMapping(uint32_t poolId) noexcept
{
    return poolId < MAX_POOLS ? readyMappings_[poolId].load(std::memory_order_acquire) : nullptr;
}

const PayloadPoolMapping* PayloadPoolMappingManager::GetPoolMapping(uint32_t poolId) const noexcept
{
    return poolId < MAX_POOLS ? readyMappings_[poolId].load(std::memory_order_acquire) : nullptr;
}

std::unique_ptr<PayloadTransferSession> PayloadPoolMappingManager::CreatePayloadTransferSession(
    PayloadMemoryDomain payloadMemoryDomain, PayloadMemorySharingMethod sharingMethod, uint32_t deviceId,
    std::string& error) noexcept
{
    try {
        std::lock_guard<std::mutex> lock(setupMutex_);
        if (!connectorRegistry_ || !connectorRegistry_->IsValid()) {
            error = connectorRegistry_ ? connectorRegistry_->Error() : "payload pool connector registry is unavailable";
            return {};
        }
        return connectorRegistry_->CreatePayloadTransferSession(payloadMemoryDomain, sharingMethod, deviceId, error);
    } catch (...) {
        error = "exception while creating payload transfer session";
        return {};
    }
}

void PayloadPoolMappingManager::UnmapAll() noexcept
{
    std::lock_guard<std::mutex> lock(setupMutex_);
    for (uint32_t poolId = 0U; poolId < MAX_POOLS; ++poolId) {
        readyMappings_[poolId].store(nullptr, std::memory_order_release);
    }
    for (auto& mapping : ownedMappings_) {
        if (mapping) {
            mapping->Unmap();
            mapping.reset();
        }
    }
    if (connectorRegistry_) {
        connectorRegistry_->DisconnectAll();
    }
    controlShmName_.clear();
}

} // namespace dma_broker
