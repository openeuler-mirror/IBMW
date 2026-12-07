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

#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_provider.h"

#include <acl/acl.h>

#include <array>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <string>

namespace dma_broker {
namespace {
constexpr size_t IPC_KEY_BUFFER_SIZE = 256U;
constexpr size_t IPC_KEY_LENGTH = 65U;
constexpr uint32_t MAX_NPU_DEVICES = 64U;

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
{
    const uint64_t remainder = value % alignment;
    return remainder == 0U ? value : value + alignment - remainder;
}

bool IsPowerOfTwo(uint64_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

std::string AclFailure(const char* operation, aclError value)
{
    return std::string{operation} + " failed with aclError=" + std::to_string(value);
}
} // namespace

struct CannHbmPayloadPoolProvider::Impl {
    struct Device {
        bool active{false};
        aclrtContext context{nullptr};
    };

    struct Pool {
        bool active{false};
        uint32_t deviceId{INVALID_DEVICE_ID};
        size_t size{0U};
        void* deviceBase{nullptr};
        std::string importKey;
    };

    Impl() noexcept : aclInitialized(aclInit(nullptr) == ACL_SUCCESS) {}

    ~Impl() noexcept
    {
        for (auto& pool : pools) {
            Cleanup(pool);
        }
        for (uint32_t deviceId = 0U; deviceId < devices.size(); ++deviceId) {
            auto& device = devices[deviceId];
            if (!device.active) {
                continue;
            }
            (void)aclrtSetCurrentContext(device.context);
            (void)aclrtSynchronizeDevice();
            (void)aclrtDestroyContext(device.context);
            (void)aclrtResetDevice(static_cast<int32_t>(deviceId));
        }
        if (aclInitialized) {
            (void)aclFinalize();
        }
    }

    bool EnsureDevice(uint32_t deviceId, std::string& error) noexcept
    {
        auto& device = devices[deviceId];
        if (device.active) {
            return MakeCurrent(deviceId, error);
        }
        aclError status = aclrtSetDevice(static_cast<int32_t>(deviceId));
        if (status != ACL_SUCCESS) {
            error = AclFailure("aclrtSetDevice", status);
            return false;
        }
        status = aclrtCreateContext(&device.context, static_cast<int32_t>(deviceId));
        if (status != ACL_SUCCESS) {
            error = AclFailure("aclrtCreateContext", status);
            return false;
        }
        device.active = true;
        return MakeCurrent(deviceId, error);
    }

    bool MakeCurrent(uint32_t deviceId, std::string& error) const noexcept
    {
        if (deviceId >= devices.size() || !devices[deviceId].active) {
            error = "CANN device context is not initialized";
            return false;
        }
        const aclError status = aclrtSetCurrentContext(devices[deviceId].context);
        if (status != ACL_SUCCESS) {
            error = AclFailure("aclrtSetCurrentContext", status);
            return false;
        }
        return true;
    }

    void Cleanup(Pool& pool) noexcept
    {
        if (pool.deviceId < devices.size() && devices[pool.deviceId].active) {
            std::string ignored;
            (void)MakeCurrent(pool.deviceId, ignored);
        }
        if (!pool.importKey.empty()) {
            (void)aclrtIpcMemClose(pool.importKey.c_str());
        }
        if (pool.deviceBase) {
            (void)aclrtFree(pool.deviceBase);
        }
        pool = Pool{};
    }

    bool AllocateAndExport(Pool& pool, uint32_t deviceId, uint64_t poolBytes, uint64_t alignment,
                           std::string& error) noexcept
    {
        pool.deviceId = deviceId;
        pool.size = static_cast<size_t>(poolBytes);
        aclError status = aclrtMalloc(&pool.deviceBase, pool.size, ACL_MEM_MALLOC_HUGE_FIRST);
        if (status != ACL_SUCCESS) {
            error = AclFailure("aclrtMalloc", status);
            Cleanup(pool);
            return false;
        }
        if (reinterpret_cast<uintptr_t>(pool.deviceBase) % alignment != 0U) {
            error = "aclrtMalloc returned an address that violates the requested alignment";
            Cleanup(pool);
            return false;
        }

        std::array<char, IPC_KEY_BUFFER_SIZE> key{};
        status = aclrtIpcMemGetExportKey(pool.deviceBase, pool.size, key.data(), IPC_KEY_LENGTH,
                                         ACL_RT_IPC_MEM_EXPORT_FLAG_DEFAULT);
        if (status != ACL_SUCCESS) {
            error = AclFailure("aclrtIpcMemGetExportKey", status);
            Cleanup(pool);
            return false;
        }
        pool.importKey = key.data();
        pool.active = true;
        return true;
    }

    bool aclInitialized{false};
    mutable std::mutex mutex;
    std::array<Device, MAX_NPU_DEVICES> devices{};
    std::array<Pool, MAX_POOLS> pools{};
};

CannHbmPayloadPoolProvider::CannHbmPayloadPoolProvider() noexcept : impl_(new(std::nothrow) Impl) {}

CannHbmPayloadPoolProvider::~CannHbmPayloadPoolProvider() noexcept = default;

PayloadMemorySharingMethod CannHbmPayloadPoolProvider::GetPayloadMemorySharingMethod() const noexcept
{
    return PayloadMemorySharingMethod::CANN_IPC;
}

namespace {
bool ComputeHbmPoolGeometry(const PayloadPoolCreateInfo& createInfo, uint64_t& alignment, uint64_t& stride,
                            uint64_t& poolBytes, std::string& error) noexcept
{
    alignment = createInfo.alignment == 0U ? 64U : createInfo.alignment;
    if (!IsPowerOfTwo(alignment)) {
        error = "CANN HBM alignment is not a power of two";
        return false;
    }
    stride = AlignUp(createInfo.payloadCapacity, alignment);
    if (stride > std::numeric_limits<uint64_t>::max() / createInfo.chunkCount) {
        error = "CANN HBM pool size overflow";
        return false;
    }
    poolBytes = AlignUp(stride * createInfo.chunkCount,
                        createInfo.allocationAlignment ? createInfo.allocationAlignment : alignment);
    if (poolBytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        error = "CANN HBM pool does not fit size_t";
        return false;
    }
    return true;
}
} // namespace

bool CannHbmPayloadPoolProvider::CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                                            std::string& error) noexcept
{
    if (!impl_) {
        error = "failed to allocate CANN payload pool provider state";
        return false;
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->aclInitialized) {
        error = "aclInit failed while constructing CANN payload pool provider";
        return false;
    }
    if (createInfo.poolId >= impl_->pools.size() || impl_->pools[createInfo.poolId].active ||
        createInfo.payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM ||
        createInfo.sharingMethod != GetPayloadMemorySharingMethod() || createInfo.deviceId >= impl_->devices.size() ||
        createInfo.chunkCount == 0U || createInfo.payloadCapacity == 0U ||
        !impl_->EnsureDevice(createInfo.deviceId, error)) {
        if (error.empty()) {
            error = "invalid CANN HBM pool request";
        }
        return false;
    }

    uint64_t alignment, stride, poolBytes;
    if (!ComputeHbmPoolGeometry(createInfo, alignment, stride, poolBytes, error)) {
        return false;
    }

    auto& pool = impl_->pools[createInfo.poolId];
    if (!impl_->AllocateAndExport(pool, createInfo.deviceId, poolBytes, alignment, error)) {
        return false;
    }

    descriptor.descriptorVersion = PAYLOAD_POOL_DESCRIPTOR_VERSION;
    descriptor.descriptorId = createInfo.poolId + 1U;
    descriptor.poolId = createInfo.poolId;
    descriptor.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
    descriptor.sharingMethod = GetPayloadMemorySharingMethod();
    descriptor.deviceId = createInfo.deviceId;
    descriptor.chunkCount = createInfo.chunkCount;
    descriptor.alignment = static_cast<uint32_t>(alignment);
    descriptor.payloadStrideBytes = stride;
    descriptor.payloadCapacity = createInfo.payloadCapacity;
    descriptor.poolSizeBytes = poolBytes;
    return true;
}

bool CannHbmPayloadPoolProvider::GrantProcessAccess(uint32_t poolId, int32_t processId, std::string& error) noexcept
{
    if (!impl_) {
        error = "CANN payload pool provider is unavailable";
        return false;
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (poolId >= impl_->pools.size() || !impl_->pools[poolId].active || processId <= 0 ||
        !impl_->MakeCurrent(impl_->pools[poolId].deviceId, error)) {
        if (error.empty()) {
            error = "invalid CANN importer authorization";
        }
        return false;
    }
    int32_t importerPid = processId;
    const aclError status = aclrtIpcMemSetImportPid(impl_->pools[poolId].importKey.c_str(), &importerPid, 1U);
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclrtIpcMemSetImportPid", status);
        return false;
    }
    return true;
}

bool CannHbmPayloadPoolProvider::GetPoolAccessToken(uint32_t poolId, std::string& accessToken,
                                                    std::string& error) const noexcept
{
    if (!impl_) {
        error = "CANN payload pool provider is unavailable";
        return false;
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (poolId >= impl_->pools.size() || !impl_->pools[poolId].active) {
        error = "CANN HBM pool does not exist";
        return false;
    }
    accessToken = impl_->pools[poolId].importKey;
    return true;
}

void CannHbmPayloadPoolProvider::DestroyPool(uint32_t poolId) noexcept
{
    if (!impl_) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (poolId < impl_->pools.size()) {
        impl_->Cleanup(impl_->pools[poolId]);
    }
}

void* CannHbmPayloadPoolProvider::OwnerAddress(uint32_t poolId) const noexcept
{
    if (!impl_) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (poolId >= impl_->pools.size() || !impl_->pools[poolId].active) {
        return nullptr;
    }
    std::string error;
    if (!impl_->MakeCurrent(impl_->pools[poolId].deviceId, error)) {
        return nullptr;
    }
    return impl_->pools[poolId].deviceBase;
}

} // namespace dma_broker
