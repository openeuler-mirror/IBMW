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
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_transfer_session.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_mapping.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_provider.h"
#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"
#include "dma_broker/internal/mepoo/payload_shm_segment.h"
#include "test_helpers.h"

#include <array>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>

namespace {
using namespace dma_broker;

class PayloadPoolMappingTest : public ::testing::Test {
public:
    void SetUp() override
    {
        controlShmName = test::UniqueShmName("dma_broker_payload_mapping");
        payloadShmName = PayloadShmSegment::MakeName(controlShmName, POOL_ID);
        test::CleanupShm(payloadShmName);
    }

    void TearDown() override { test::CleanupShm(payloadShmName); }

    static PayloadPoolMappingConfig MappingConfig() noexcept
    {
        PayloadPoolMappingConfig config{};
        config.poolId = POOL_ID;
        config.payloadMemoryDomain = PayloadMemoryDomain::CPU_SHM;
        config.sharingMethod = PayloadMemorySharingMethod::POSIX_SHM;
        config.deviceId = INVALID_DEVICE_ID;
        config.chunkCount = 2U;
        config.alignment = 64U;
        config.payloadCapacity = 64U;
        config.payloadStrideBytes = 64U;
        config.poolSizeBytes = 128U;
        return config;
    }

    static PayloadPoolCreateInfo CreateInfo() noexcept
    {
        PayloadPoolCreateInfo info{};
        info.poolId = POOL_ID;
        info.payloadMemoryDomain = PayloadMemoryDomain::CPU_SHM;
        info.sharingMethod = PayloadMemorySharingMethod::POSIX_SHM;
        info.deviceId = INVALID_DEVICE_ID;
        info.chunkCount = 2U;
        info.alignment = 64U;
        info.payloadCapacity = 64U;
        return info;
    }

    static PayloadPoolMappingConfig CannHbmMappingConfig() noexcept
    {
        auto config = MappingConfig();
        config.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
        config.sharingMethod = PayloadMemorySharingMethod::CANN_IPC;
        config.deviceId = 0U;
        return config;
    }

    static PayloadPoolAccess PoolAccess(const PayloadPoolDescriptor& descriptor, const std::string& token)
    {
        PayloadPoolAccess access{};
        access.descriptor = descriptor;
        access.accessToken = token;
        return access;
    }

    static constexpr uint32_t POOL_ID = 3U;
    std::string controlShmName;
    std::string payloadShmName;
};

TEST_F(PayloadPoolMappingTest, CpuMappingsFindPayloadAddressAndChunkIdForTheSamePool)
{
    CpuShmPayloadPoolProvider provider{controlShmName};
    PayloadPoolDescriptor descriptor{};
    std::string error;
    ASSERT_TRUE(provider.CreatePool(CreateInfo(), descriptor, error)) << error;
    std::string token;
    ASSERT_TRUE(provider.GetPoolAccessToken(POOL_ID, token, error)) << error;
    const auto access = PoolAccess(descriptor, token);

    CpuShmPayloadPoolMapping writer{MappingConfig()};
    CpuShmPayloadPoolMapping opener{MappingConfig()};

    ASSERT_TRUE(writer.Map(access, error)) << error;
    ASSERT_TRUE(opener.Map(access, error)) << error;
    ASSERT_TRUE(writer.IsReady());
    ASSERT_TRUE(opener.IsReady());

    const auto chunk0 = writer.GetPayloadMemoryInfoByChunkId(0U);
    const auto chunk1 = writer.GetPayloadMemoryInfoByChunkId(1U);
    ASSERT_TRUE(chunk0.CanCpuAccessDirectly());
    ASSERT_TRUE(chunk1.CanCpuAccessDirectly());
    EXPECT_EQ(static_cast<uint8_t*>(chunk1.payloadAddress) - static_cast<uint8_t*>(chunk0.payloadAddress), 64);

    const std::array<uint8_t, 8U> source{{1U, 3U, 5U, 7U, 9U, 11U, 13U, 15U}};
    std::array<uint8_t, 8U> destination{};
    CpuShmPayloadTransferSession writerSession;
    CpuShmPayloadTransferSession readerSession;
    ASSERT_TRUE(writerSession.Write(chunk1, source.data(), source.size(), error)) << error;
    const auto openerChunk1 = opener.GetPayloadMemoryInfoByChunkId(1U);
    ASSERT_TRUE(readerSession.Read(destination.data(), destination.size(), openerChunk1, destination.size(), error))
        << error;
    EXPECT_EQ(destination, source);

    uint32_t chunkId = INVALID_CHUNK_ID;
    ASSERT_TRUE(opener.TryGetChunkIdByPayloadAddress(openerChunk1.payloadAddress, chunkId));
    EXPECT_EQ(chunkId, 1U);
    EXPECT_FALSE(
        opener.TryGetChunkIdByPayloadAddress(static_cast<uint8_t*>(openerChunk1.payloadAddress) + 1U, chunkId));
    EXPECT_FALSE(opener.TryGetChunkIdByPayloadAddress(destination.data(), chunkId));
    opener.Unmap();
    EXPECT_FALSE(opener.IsReady());
}

TEST_F(PayloadPoolMappingTest, InvalidLayoutAndOutOfRangeAccessAreRejected)
{
    auto config = MappingConfig();
    config.payloadStrideBytes = 32U;
    CpuShmPayloadPoolMapping invalid{config};
    std::string error;
    PayloadPoolAccess invalidAccess{};
    EXPECT_FALSE(invalid.Map(invalidAccess, error));
    EXPECT_FALSE(error.empty());

    CpuShmPayloadPoolProvider provider{controlShmName};
    PayloadPoolDescriptor descriptor{};
    ASSERT_TRUE(provider.CreatePool(CreateInfo(), descriptor, error)) << error;
    std::string token;
    ASSERT_TRUE(provider.GetPoolAccessToken(POOL_ID, token, error)) << error;
    CpuShmPayloadPoolMapping mapping{MappingConfig()};
    ASSERT_TRUE(mapping.Map(PoolAccess(descriptor, token), error)) << error;
    EXPECT_FALSE(mapping.GetPayloadMemoryInfoByChunkId(2U).HasPayloadAddress());
    std::array<uint8_t, 65U> tooLarge{};
    CpuShmPayloadTransferSession session;
    EXPECT_FALSE(session.Write(mapping.GetPayloadMemoryInfoByChunkId(0U), tooLarge.data(), tooLarge.size(), error));
}

TEST_F(PayloadPoolMappingTest, CannHbmMappingRequiresCannPoolAndProcessContext)
{
    std::string error;
    std::array<uint8_t, 8U> payload{};
    uint32_t chunkId = INVALID_CHUNK_ID;

    CannHbmPayloadPoolMapping unmapped{CannHbmMappingConfig(), nullptr};
    EXPECT_FALSE(unmapped.IsReady());
    EXPECT_FALSE(unmapped.GetPayloadMemoryInfoByChunkId(0U).HasPayloadAddress());
    EXPECT_FALSE(unmapped.TryGetChunkIdByPayloadAddress(payload.data(), chunkId));
    EXPECT_EQ(chunkId, INVALID_CHUNK_ID);
    PayloadPoolAccess access{};
    access.descriptor.descriptorVersion = PAYLOAD_POOL_DESCRIPTOR_VERSION;
    access.descriptor.descriptorId = 1U;
    access.descriptor.poolId = POOL_ID;
    access.descriptor.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
    access.descriptor.sharingMethod = PayloadMemorySharingMethod::CANN_IPC;
    access.descriptor.deviceId = 0U;
    access.descriptor.chunkCount = 2U;
    access.descriptor.alignment = 64U;
    access.descriptor.payloadCapacity = 64U;
    access.descriptor.payloadStrideBytes = 64U;
    access.descriptor.poolSizeBytes = 128U;
    access.accessToken = "not-an-import-key";
    EXPECT_FALSE(unmapped.Map(access, error));

    auto cpuConfig = MappingConfig();
    CannHbmPayloadPoolMapping cpuPool{cpuConfig, nullptr};
    EXPECT_FALSE(cpuPool.IsReady());
    EXPECT_FALSE(cpuPool.GetPayloadMemoryInfoByChunkId(0U).HasPayloadAddress());

    auto unsupportedConfig = CannHbmMappingConfig();
    unsupportedConfig.sharingMethod = PayloadMemorySharingMethod::DEVMM_P2P;
    CannHbmPayloadPoolMapping unsupported{unsupportedConfig, nullptr};
    EXPECT_FALSE(unsupported.IsReady());
    EXPECT_FALSE(unsupported.GetPayloadMemoryInfoByChunkId(0U).HasPayloadAddress());
}

TEST_F(PayloadPoolMappingTest, PayloadPoolMappingManagerReusesOneCpuMapping)
{
    CpuShmPayloadPoolProvider provider{controlShmName};
    PayloadPoolDescriptor descriptor{};
    std::string error;
    ASSERT_TRUE(provider.CreatePool(CreateInfo(), descriptor, error)) << error;

    PayloadPoolMappingManager mappings;
    ASSERT_TRUE(mappings.EnsureCpuPoolMapped(controlShmName, MappingConfig(), error)) << error;
    auto* first = mappings.GetPoolMapping(POOL_ID);
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(mappings.EnsureCpuPoolMapped(controlShmName, MappingConfig(), error)) << error;
    EXPECT_EQ(mappings.GetPoolMapping(POOL_ID), first);

    auto session = mappings.CreatePayloadTransferSession(
        PayloadMemoryDomain::CPU_SHM, PayloadMemorySharingMethod::POSIX_SHM, INVALID_DEVICE_ID, error);
    ASSERT_NE(session, nullptr) << error;
    EXPECT_TRUE(session->IsValid());
}

} // namespace
