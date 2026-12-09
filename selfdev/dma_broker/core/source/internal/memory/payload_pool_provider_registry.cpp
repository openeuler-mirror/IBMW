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

#include "dma_broker/internal/memory/payload_pool_provider_registry.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace dma_broker {

PayloadPoolProviderRegistry::~PayloadPoolProviderRegistry() noexcept
{
    DestroyPools();
}

bool PayloadPoolProviderRegistry::RegisterProvider(std::unique_ptr<PayloadPoolProvider> provider,
                                                   std::string& error) noexcept
{
    if (!provider || provider->GetPayloadMemorySharingMethod() == PayloadMemorySharingMethod::NONE) {
        error = "cannot register an empty payload pool provider";
        return false;
    }
    if (HasProvider(provider->GetPayloadMemorySharingMethod())) {
        error = std::string{"payload pool provider already registered: "} +
                PayloadMemorySharingMethodName(provider->GetPayloadMemorySharingMethod());
        return false;
    }

    const auto sharingMethod = provider->GetPayloadMemorySharingMethod();
    entries_.push_back(Entry{sharingMethod, std::move(provider)});
    return true;
}

bool PayloadPoolProviderRegistry::ValidateConfiguredProviders(const BrokerConfig& config,
                                                              std::string& error) const noexcept
{
    for (const auto& pool : config.pools) {
        const auto sharingMethod = pool.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                       ? PayloadMemorySharingMethod::POSIX_SHM
                                       : pool.sharingMethod;
        if (HasProvider(sharingMethod)) {
            continue;
        }
        if (sharingMethod == PayloadMemorySharingMethod::CANN_IPC) {
            error = "CANN HBM pool requested, but the built-in CANN provider is unavailable";
        } else {
            error =
                std::string{"payload pool provider is not built in: "} + PayloadMemorySharingMethodName(sharingMethod);
        }
        return false;
    }
    return true;
}

bool PayloadPoolProviderRegistry::CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                                             std::string& error) noexcept
{
    auto* entry = FindEntry(createInfo.sharingMethod);
    if (!entry || !entry->provider) {
        error = std::string{"payload pool provider is not registered: "} +
                PayloadMemorySharingMethodName(createInfo.sharingMethod);
        return false;
    }
    if (!entry->provider->CreatePool(createInfo, descriptor, error)) {
        return false;
    }
    if (!ValidateDescriptor(createInfo, descriptor, error)) {
        entry->provider->DestroyPool(createInfo.poolId);
        descriptor = PayloadPoolDescriptor{};
        return false;
    }
    createdPools_.push_back(CreatedPool{createInfo.sharingMethod, createInfo.poolId});
    return true;
}

bool PayloadPoolProviderRegistry::GrantProcessAccess(PayloadMemorySharingMethod sharingMethod, uint32_t poolId,
                                                     int32_t processId, std::string& error) noexcept
{
    auto* entry = FindEntry(sharingMethod);
    if (!entry || !entry->provider) {
        error =
            std::string{"payload pool provider is not registered: "} + PayloadMemorySharingMethodName(sharingMethod);
        return false;
    }
    return entry->provider->GrantProcessAccess(poolId, processId, error);
}

bool PayloadPoolProviderRegistry::GetPoolAccessToken(PayloadMemorySharingMethod sharingMethod, uint32_t poolId,
                                                     std::string& accessToken, std::string& error) const noexcept
{
    const auto* entry = FindEntry(sharingMethod);
    if (!entry || !entry->provider) {
        error =
            std::string{"payload pool provider is not registered: "} + PayloadMemorySharingMethodName(sharingMethod);
        return false;
    }
    return entry->provider->GetPoolAccessToken(poolId, accessToken, error);
}

bool PayloadPoolProviderRegistry::HasProvider(PayloadMemorySharingMethod sharingMethod) const noexcept
{
    return FindEntry(sharingMethod) != nullptr;
}

void PayloadPoolProviderRegistry::DestroyPools() noexcept
{
    for (auto it = createdPools_.rbegin(); it != createdPools_.rend(); ++it) {
        auto* entry = FindEntry(it->sharingMethod);
        if (entry && entry->provider) {
            entry->provider->DestroyPool(it->poolId);
        }
    }
    createdPools_.clear();
}

void* PayloadPoolProviderRegistry::OwnerAddress(PayloadMemorySharingMethod method, uint32_t poolId) const noexcept
{
    const auto* entry = FindEntry(method);
    return entry ? entry->provider->OwnerAddress(poolId) : nullptr;
}

void PayloadPoolProviderRegistry::PreservePools() noexcept
{
    // Busy kernel pools may still be DMA targets: never call aclrtFree here.
    createdPools_.clear();
    for (auto& entry : entries_) {
        (void)entry.provider.release();
    }
}

PayloadPoolProviderRegistry::Entry* PayloadPoolProviderRegistry::FindEntry(
    PayloadMemorySharingMethod sharingMethod) noexcept
{
    auto it = std::find_if(entries_.begin(), entries_.end(),
                           [sharingMethod](const Entry& entry) { return entry.sharingMethod == sharingMethod; });
    return it == entries_.end() ? nullptr : &*it;
}

const PayloadPoolProviderRegistry::Entry* PayloadPoolProviderRegistry::FindEntry(
    PayloadMemorySharingMethod sharingMethod) const noexcept
{
    auto it = std::find_if(entries_.begin(), entries_.end(),
                           [sharingMethod](const Entry& entry) { return entry.sharingMethod == sharingMethod; });
    return it == entries_.end() ? nullptr : &*it;
}

bool PayloadPoolProviderRegistry::ValidateDescriptor(const PayloadPoolCreateInfo& createInfo,
                                                     const PayloadPoolDescriptor& descriptor,
                                                     std::string& error) noexcept
{
    const bool poolSizeFits =
        descriptor.chunkCount != 0U &&
        descriptor.payloadStrideBytes <= std::numeric_limits<uint64_t>::max() / descriptor.chunkCount &&
        descriptor.poolSizeBytes >= descriptor.payloadStrideBytes * static_cast<uint64_t>(descriptor.chunkCount);
    const bool valid =
        descriptor.descriptorVersion == PAYLOAD_POOL_DESCRIPTOR_VERSION &&
        descriptor.descriptorId != INVALID_PAYLOAD_POOL_DESCRIPTOR_ID && descriptor.poolId == createInfo.poolId &&
        descriptor.payloadMemoryDomain == createInfo.payloadMemoryDomain &&
        descriptor.sharingMethod == createInfo.sharingMethod && descriptor.deviceId == createInfo.deviceId &&
        descriptor.chunkCount == createInfo.chunkCount && descriptor.payloadCapacity == createInfo.payloadCapacity &&
        descriptor.payloadStrideBytes >= descriptor.payloadCapacity && poolSizeFits;
    if (!valid) {
        error = "payload pool provider returned an invalid descriptor";
    }
    return valid;
}

} // namespace dma_broker
