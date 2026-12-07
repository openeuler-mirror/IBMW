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
#include "dma_broker/internal/memory/payload_pool_provider_registry.h"
#include "dma_broker/internal/mepoo/payload_shm_segment.h"
#include "test_helpers.h"

#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
using namespace dma_broker;

PayloadPoolCreateInfo CpuCreateInfo(uint32_t poolId = 2U) noexcept
{
    PayloadPoolCreateInfo info{};
    info.poolId = poolId;
    info.payloadMemoryDomain = PayloadMemoryDomain::CPU_SHM;
    info.sharingMethod = PayloadMemorySharingMethod::POSIX_SHM;
    info.deviceId = INVALID_DEVICE_ID;
    info.chunkCount = 3U;
    info.alignment = 64U;
    info.payloadCapacity = 96U;
    return info;
}

class InvalidDescriptorProvider final : public PayloadPoolProvider {
public:
    PayloadMemorySharingMethod GetPayloadMemorySharingMethod() const noexcept override
    {
        return PayloadMemorySharingMethod::DEVMM_P2P;
    }

    bool CreatePool(const PayloadPoolCreateInfo& createInfo, PayloadPoolDescriptor& descriptor,
                    std::string&) noexcept override
    {
        active = true;
        descriptor.poolId = createInfo.poolId;
        descriptor.payloadMemoryDomain = createInfo.payloadMemoryDomain;
        descriptor.sharingMethod = createInfo.sharingMethod;
        descriptor.deviceId = createInfo.deviceId;
        descriptor.chunkCount = createInfo.chunkCount;
        descriptor.alignment = createInfo.alignment;
        descriptor.payloadCapacity = createInfo.payloadCapacity;
        descriptor.payloadStrideBytes = createInfo.payloadCapacity;
        descriptor.poolSizeBytes = createInfo.payloadCapacity * createInfo.chunkCount;
        descriptor.descriptorId = INVALID_PAYLOAD_POOL_DESCRIPTOR_ID;
        return true;
    }

    bool GrantProcessAccess(uint32_t, int32_t, std::string&) noexcept override { return false; }

    bool GetPoolAccessToken(uint32_t, std::string&, std::string&) const noexcept override { return false; }

    void DestroyPool(uint32_t) noexcept override
    {
        active = false;
        ++destroyCount;
    }

    bool active{false};
    uint32_t destroyCount{0U};
};

TEST(PayloadPoolProviderTest, CpuProviderCreatesGrantsDescribesAndDestroysPool)
{
    const auto controlShmName = test::UniqueShmName("dma_broker_cpu_provider");
    const auto payloadShmName = PayloadShmSegment::MakeName(controlShmName, 2U);
    test::CleanupShm(payloadShmName);

    CpuShmPayloadPoolProvider provider{controlShmName};
    PayloadPoolDescriptor descriptor{};
    std::string error;
    ASSERT_TRUE(provider.CreatePool(CpuCreateInfo(), descriptor, error)) << error;
    EXPECT_EQ(descriptor.poolId, 2U);
    EXPECT_EQ(descriptor.payloadMemoryDomain, PayloadMemoryDomain::CPU_SHM);
    EXPECT_EQ(descriptor.sharingMethod, PayloadMemorySharingMethod::POSIX_SHM);
    EXPECT_EQ(descriptor.payloadCapacity, 96U);
    EXPECT_EQ(descriptor.payloadStrideBytes, 128U);
    EXPECT_EQ(descriptor.poolSizeBytes, 384U);

    std::string accessToken;
    EXPECT_TRUE(provider.GrantProcessAccess(2U, static_cast<int32_t>(::getpid()), error)) << error;
    ASSERT_TRUE(provider.GetPoolAccessToken(2U, accessToken, error)) << error;
    EXPECT_EQ(accessToken, payloadShmName);
    EXPECT_FALSE(provider.GrantProcessAccess(2U, 0, error));

    const int fd = ::shm_open(payloadShmName.c_str(), O_RDWR, 0);
    ASSERT_GE(fd, 0);
    ::close(fd);

    provider.DestroyPool(2U);
    errno = 0;
    EXPECT_EQ(::shm_open(payloadShmName.c_str(), O_RDWR, 0), -1);
    EXPECT_EQ(errno, ENOENT);
    EXPECT_FALSE(provider.GetPoolAccessToken(2U, accessToken, error));
}

TEST(PayloadPoolProviderTest, RegistryOwnsCpuProviderAndRoutesCommonOperations)
{
    const auto controlShmName = test::UniqueShmName("dma_broker_provider_registry");
    const auto payloadShmName = PayloadShmSegment::MakeName(controlShmName, 2U);
    test::CleanupShm(payloadShmName);

    PayloadPoolProviderRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.RegisterProvider(std::make_unique<CpuShmPayloadPoolProvider>(controlShmName), error)) << error;
    EXPECT_TRUE(registry.HasProvider(PayloadMemorySharingMethod::POSIX_SHM));
    EXPECT_FALSE(registry.RegisterProvider(std::make_unique<CpuShmPayloadPoolProvider>(controlShmName), error));

    PayloadPoolDescriptor descriptor{};
    ASSERT_TRUE(registry.CreatePool(CpuCreateInfo(), descriptor, error)) << error;
    ASSERT_TRUE(
        registry.GrantProcessAccess(PayloadMemorySharingMethod::POSIX_SHM, 2U, static_cast<int32_t>(::getpid()), error))
        << error;
    std::string accessToken;
    ASSERT_TRUE(registry.GetPoolAccessToken(PayloadMemorySharingMethod::POSIX_SHM, 2U, accessToken, error)) << error;
    EXPECT_EQ(accessToken, payloadShmName);

    registry.DestroyPools();
    errno = 0;
    EXPECT_EQ(::shm_open(payloadShmName.c_str(), O_RDWR, 0), -1);
    EXPECT_EQ(errno, ENOENT);
}

TEST(PayloadPoolProviderTest, RegistryRollsBackProviderOnInvalidDescriptor)
{
    PayloadPoolProviderRegistry registry;
    auto provider = std::make_unique<InvalidDescriptorProvider>();
    auto* observed = provider.get();
    std::string error;
    ASSERT_TRUE(registry.RegisterProvider(std::move(provider), error)) << error;

    PayloadPoolCreateInfo info{};
    info.poolId = 4U;
    info.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
    info.sharingMethod = PayloadMemorySharingMethod::DEVMM_P2P;
    info.deviceId = 0U;
    info.chunkCount = 2U;
    info.alignment = 64U;
    info.payloadCapacity = 128U;
    PayloadPoolDescriptor descriptor{};
    EXPECT_FALSE(registry.CreatePool(info, descriptor, error));
    EXPECT_FALSE(observed->active);
    EXPECT_EQ(observed->destroyCount, 1U);
    EXPECT_EQ(descriptor.descriptorId, INVALID_PAYLOAD_POOL_DESCRIPTOR_ID);
}

TEST(PayloadPoolProviderTest, RegistryRejectsConfiguredStorageWithoutBuiltInProvider)
{
    PayloadPoolProviderRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.RegisterProvider(
        std::make_unique<CpuShmPayloadPoolProvider>("/dma_broker_provider_validation"), error))
        << error;

    BrokerConfig config;
    PoolSpec pool;
    pool.name = "npu_pool";
    pool.kind = PayloadPoolKind::SPECIALIZED;
    pool.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
    pool.sharingMethod = PayloadMemorySharingMethod::CANN_IPC;
    pool.deviceId = 0U;
    pool.chunkSize = 4096U;
    pool.chunkCount = 2U;
    config.pools.push_back(pool);

    EXPECT_FALSE(registry.ValidateConfiguredProviders(config, error));
    EXPECT_NE(error.find("built-in CANN provider is unavailable"), std::string::npos);
}

} // namespace
