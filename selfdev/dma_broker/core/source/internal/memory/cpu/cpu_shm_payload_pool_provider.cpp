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

#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_provider.h"

#include "dma_broker/internal/mepoo/payload_shm_segment.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <limits>
#include <utility>

namespace dma_broker {
namespace {
constexpr mode_t SHM_MODE = 0666;

bool IsPowerOfTwo(uint64_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
{
    return (value + alignment - 1U) & ~(alignment - 1U);
}

bool CreatePayloadSegment(const std::string& shmName, uint64_t poolBytes, std::string& error) noexcept
{
    ::shm_unlink(shmName.c_str());
    const int fd = ::shm_open(shmName.c_str(), O_CREAT | O_EXCL | O_RDWR, SHM_MODE);
    if (fd < 0) {
        error = std::strerror(errno);
        return false;
    }
    if (::ftruncate(fd, static_cast<off_t>(poolBytes)) != 0) {
        error = std::strerror(errno);
        ::close(fd);
        ::shm_unlink(shmName.c_str());
        return false;
    }
    ::close(fd);
    return true;
}
} // namespace

CpuShmPayloadPoolProvider::CpuShmPayloadPoolProvider(std::string controlShmName) noexcept
    : controlShmName_(std::move(controlShmName))
{}

CpuShmPayloadPoolProvider::~CpuShmPayloadPoolProvider() noexcept
{
    for (uint32_t poolId = 0U; poolId < pools_.size(); ++poolId) {
        DestroyPool(poolId);
    }
}

PayloadMemorySharingMethod CpuShmPayloadPoolProvider::GetPayloadMemorySharingMethod() const noexcept
{
    return PayloadMemorySharingMethod::POSIX_SHM;
}

bool CpuShmPayloadPoolProvider::CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                                           std::string& error) noexcept
{
    if (createInfo.poolId >= pools_.size() || pools_[createInfo.poolId].active ||
        createInfo.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM ||
        createInfo.sharingMethod != GetPayloadMemorySharingMethod() || createInfo.deviceId != INVALID_DEVICE_ID ||
        createInfo.chunkCount == 0U || createInfo.payloadCapacity == 0U || !IsPowerOfTwo(createInfo.alignment)) {
        error = "invalid CPU SHM payload pool request";
        return false;
    }

    const uint64_t stride = AlignUp(createInfo.payloadCapacity, createInfo.alignment);
    if (stride > std::numeric_limits<uint64_t>::max() / createInfo.chunkCount) {
        error = "CPU SHM payload pool size overflow";
        return false;
    }
    const uint64_t poolBytes =
        AlignUp(stride * createInfo.chunkCount,
                createInfo.allocationAlignment ? createInfo.allocationAlignment : createInfo.alignment);
    if (poolBytes > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        error = "CPU SHM payload pool does not fit off_t";
        return false;
    }

    const auto shmName = PayloadShmSegment::MakeName(controlShmName_, createInfo.poolId);
    if (!CreatePayloadSegment(shmName, poolBytes, error)) {
        return false;
    }

    auto& pool = pools_[createInfo.poolId];
    pool.active = true;
    pool.shmName = shmName;

    descriptor.descriptorVersion = PAYLOAD_POOL_DESCRIPTOR_VERSION;
    descriptor.descriptorId = createInfo.poolId + 1U;
    descriptor.poolId = createInfo.poolId;
    descriptor.payloadMemoryDomain = createInfo.payloadMemoryDomain;
    descriptor.sharingMethod = GetPayloadMemorySharingMethod();
    descriptor.deviceId = createInfo.deviceId;
    descriptor.chunkCount = createInfo.chunkCount;
    descriptor.alignment = createInfo.alignment;
    descriptor.payloadStrideBytes = stride;
    descriptor.payloadCapacity = createInfo.payloadCapacity;
    descriptor.poolSizeBytes = poolBytes;
    return true;
}

bool CpuShmPayloadPoolProvider::GrantProcessAccess(uint32_t poolId, int32_t processId, std::string& error) noexcept
{
    if (poolId >= pools_.size() || !pools_[poolId].active || processId <= 0) {
        error = "invalid CPU SHM process access request";
        return false;
    }
    return true;
}

bool CpuShmPayloadPoolProvider::GetPoolAccessToken(uint32_t poolId, std::string& accessToken,
                                                   std::string& error) const noexcept
{
    if (poolId >= pools_.size() || !pools_[poolId].active) {
        error = "CPU SHM payload pool does not exist";
        return false;
    }
    accessToken = pools_[poolId].shmName;
    return true;
}

void CpuShmPayloadPoolProvider::DestroyPool(uint32_t poolId) noexcept
{
    if (poolId >= pools_.size() || !pools_[poolId].active) {
        return;
    }
    ::shm_unlink(pools_[poolId].shmName.c_str());
    pools_[poolId] = Pool{};
}

} // namespace dma_broker
