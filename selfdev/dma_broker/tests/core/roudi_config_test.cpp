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

#include "dma_broker/roudi/roudi_config.h"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

namespace {
using namespace dma_broker;

class TemporaryConfig {
public:
    explicit TemporaryConfig(const std::string& contents)
    {
        static std::atomic<uint32_t> counter{0U};
        mPath = "/tmp/dma_broker_config_" + std::to_string(::getpid()) + "_" +
                std::to_string(counter.fetch_add(1U, std::memory_order_relaxed)) + ".toml";
        std::ofstream out{mPath};
        out << contents;
    }

    ~TemporaryConfig() { std::remove(mPath.c_str()); }

    const std::string& Path() const noexcept { return mPath; }

private:
    std::string mPath;
};

TEST(RoudiConfigTest, LoadsGeneralAndSpecializedPools)
{
    TemporaryConfig config{R"(
[broker]
allow_larger_pool_fallback = true
default_max_held_per_subscriber = 6

[[pools]]
name = "general_4k"
kind = "general"
chunk_size = 4096
chunk_count = 8

[[pools]]
name = "camera_pool"
kind = "specialized"
chunk_size = 3600000
chunk_count = 4

[[topics]]
name = "camera/front"
pool = "camera_pool"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    ASSERT_EQ(result.config.pools.size(), 2U);
    ASSERT_EQ(result.config.topics.size(), 1U);
    EXPECT_TRUE(result.config.broker.allowLargerPoolFallback);
    EXPECT_EQ(result.config.broker.defaultMaxHeldPerSubscriber, 6U);
    EXPECT_EQ(result.config.pools[0].kind, PayloadPoolKind::GENERAL);
    EXPECT_EQ(result.config.pools[1].kind, PayloadPoolKind::SPECIALIZED);
    EXPECT_EQ(result.config.topics[0].pool, "camera_pool");
}

TEST(RoudiConfigTest, AllowsGeneralPoolsWithoutConfiguredTopics)
{
    TemporaryConfig config{R"(
[[pools]]
name = "general_1k"
kind = "general"
chunk_size = 1024
chunk_count = 8
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    EXPECT_TRUE(result.config.topics.empty());
    EXPECT_EQ(result.config.pools[0].payloadMemoryDomain, PayloadMemoryDomain::CPU_SHM);
    EXPECT_EQ(result.config.pools[0].sharingMethod, PayloadMemorySharingMethod::NONE);
}

TEST(RoudiConfigTest, ReportsPoolSizeErrorBeforeDmaRegistrationAndTopicErrors)
{
    TemporaryConfig config{R"(
[[pools]]
name = "camera_pool"
kind = "specialized"
chunk_size = 0
chunk_count = 8
dma_registration = "ascend_p2p"

[[topics]]
name = "camera/front"
pool = "unknown"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_EQ(result.error, "pool 'camera_pool' has chunk_size = 0");
}

TEST(RoudiConfigTest, ConfiguredRosTypeIsOptionalButValidated)
{
    const std::string base =
        "[[pools]]\nname=\"p\"\nkind=\"specialized\"\n"
        "chunk_size=4096\nchunk_count=4\n[[topics]]\nname=\"typed\"\npool=\"p\"\n";
    TemporaryConfig legacy{base};
    EXPECT_FALSE(LoadBrokerConfig(legacy.Path()).hasError);
    TemporaryConfig typed{base + "ros_type=\"test_msgs/msg/Record\"\n"};
    auto result = LoadBrokerConfig(typed.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    EXPECT_EQ(result.config.topics[0].rosType, "test_msgs/msg/Record");
    for (const auto& type : {std::string(), std::string("bad type"), std::string(256, 'x')}) {
        TemporaryConfig invalid{base + "ros_type=\"" + type + "\"\n"};
        EXPECT_TRUE(LoadBrokerConfig(invalid.Path()).hasError);
    }
}

TEST(RoudiConfigTest, AllowsExplicitPosixShmForCpuPool)
{
    TemporaryConfig config{R"(
[[pools]]
name = "general_1k"
kind = "general"
payload_memory_domain = "cpu_shm"
sharing_method = "posix_shm"
chunk_size = 1024
chunk_count = 8
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    EXPECT_EQ(result.config.pools[0].payloadMemoryDomain, PayloadMemoryDomain::CPU_SHM);
    EXPECT_EQ(result.config.pools[0].sharingMethod, PayloadMemorySharingMethod::POSIX_SHM);
}

TEST(RoudiConfigTest, LoadsLegacyMemoryDomainAliasForCompatibility)
{
    TemporaryConfig config{R"(
[[pools]]
name = "legacy_cpu_pool"
kind = "general"
memory_domain = "cpu_shm"
sharing_method = "posix_shm"
chunk_size = 1024
chunk_count = 8
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    ASSERT_EQ(result.config.pools.size(), 1U);
    EXPECT_EQ(result.config.pools[0].payloadMemoryDomain, PayloadMemoryDomain::CPU_SHM);
}

TEST(RoudiConfigTest, LoadsSpecializedCannHbmPool)
{
    TemporaryConfig config{R"(
[[pools]]
name = "front_rgb_npu"
kind = "specialized"
payload_memory_domain = "npu_hbm"
sharing_method = "cann"
device_id = 0
alignment = 2_097_152
chunk_size = 6_220_800
chunk_count = 8

[[topics]]
name = "camera/front/rgb_npu"
pool = "front_rgb_npu"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    ASSERT_EQ(result.config.pools.size(), 1U);
    const auto& pool = result.config.pools.front();
    EXPECT_EQ(pool.payloadMemoryDomain, PayloadMemoryDomain::NPU_HBM);
    EXPECT_EQ(pool.sharingMethod, PayloadMemorySharingMethod::CANN_IPC);
    EXPECT_EQ(pool.deviceId, 0U);
    EXPECT_EQ(pool.alignment, 2097152U);
}

TEST(RoudiConfigTest, LoadsLegacyBackendAliasForCompatibility)
{
    TemporaryConfig config{R"(
[[pools]]
name = "legacy_npu"
kind = "specialized"
payload_memory_domain = "npu_hbm"
backend = "cann"
device_id = 0
alignment = 64
chunk_size = 4096
chunk_count = 2

[[topics]]
name = "npu/legacy"
pool = "legacy_npu"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    ASSERT_EQ(result.config.pools.size(), 1U);
    EXPECT_EQ(result.config.pools[0].sharingMethod, PayloadMemorySharingMethod::CANN_IPC);
}

TEST(RoudiConfigTest, LoadsLegacyStorageAliasForCompatibility)
{
    TemporaryConfig config{R"(
[[pools]]
name = "legacy_npu"
kind = "specialized"
payload_memory_domain = "npu_hbm"
storage = "cann"
device_id = 0
alignment = 64
chunk_size = 4096
chunk_count = 2

[[topics]]
name = "npu/legacy"
pool = "legacy_npu"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_FALSE(result.hasError) << result.error;
    ASSERT_EQ(result.config.pools.size(), 1U);
    EXPECT_EQ(result.config.pools[0].sharingMethod, PayloadMemorySharingMethod::CANN_IPC);
}

TEST(RoudiConfigTest, RejectsRemovedDynamicProviderLibrarySetting)
{
    TemporaryConfig config{R"(
[broker]
cann_provider_library = "/opt/dma/lib/libdma_broker_cann_provider.so"

[[pools]]
name = "general_1k"
kind = "general"
chunk_size = 1024
chunk_count = 2
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("unknown broker field"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsNpuGeneralPool)
{
    TemporaryConfig config{R"(
[[pools]]
name = "bad_npu"
kind = "general"
payload_memory_domain = "npu_hbm"
sharing_method = "cann"
device_id = 0
chunk_size = 4096
chunk_count = 2
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("must be specialized"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsNpuPoolWithoutSharingMethod)
{
    TemporaryConfig config{R"(
[[pools]]
name = "bad_npu"
kind = "specialized"
payload_memory_domain = "npu_hbm"
device_id = 0
chunk_size = 4096
chunk_count = 2

[[topics]]
name = "npu/data"
pool = "bad_npu"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("external sharing_method"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsPosixShmSharingMethodForNpuPool)
{
    TemporaryConfig config{R"(
[[pools]]
name = "bad_npu"
kind = "specialized"
payload_memory_domain = "npu_hbm"
sharing_method = "posix_shm"
device_id = 0
chunk_size = 4096
chunk_count = 2

[[topics]]
name = "npu/data"
pool = "bad_npu"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("external sharing_method"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsTopicBoundToGeneralPool)
{
    TemporaryConfig config{R"(
[[pools]]
name = "general_1k"
kind = "general"
chunk_size = 1024
chunk_count = 8

[[topics]]
name = "camera/front"
pool = "general_1k"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("must reference a specialized pool"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsMissingPoolKind)
{
    TemporaryConfig config{R"(
[[pools]]
name = "general_1k"
chunk_size = 1024
chunk_count = 8
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("missing kind"), std::string::npos);
}

TEST(RoudiConfigTest, RejectsSpecializedPoolBoundTwice)
{
    TemporaryConfig config{R"(
[[pools]]
name = "camera_pool"
kind = "specialized"
chunk_size = 4096
chunk_count = 8

[[topics]]
name = "camera/front"
pool = "camera_pool"

[[topics]]
name = "camera/rear"
pool = "camera_pool"
)"};

    const auto result = LoadBrokerConfig(config.Path());
    ASSERT_TRUE(result.hasError);
    EXPECT_NE(result.error.find("bound to more than one topic"), std::string::npos);
}

TEST(RoudiConfigTest, LoadsSensorHubProfile5KernelPools)
{
    const auto result = LoadBrokerConfig(SENSORHUB_BROKER_CONFIG);
    ASSERT_FALSE(result.hasError) << result.error;
    EXPECT_TRUE(result.config.broker.kernelManagement);
    EXPECT_EQ(result.config.broker.defaultMaxHeldPerSubscriber, 8U);
    ASSERT_EQ(result.config.pools.size(), 4U);
    ASSERT_EQ(result.config.topics.size(), 3U);

    const auto& general = result.config.pools.front();
    EXPECT_EQ(general.name, "general_64k");
    EXPECT_EQ(general.kind, PayloadPoolKind::GENERAL);
    EXPECT_EQ(general.payloadMemoryDomain, PayloadMemoryDomain::CPU_SHM);
    EXPECT_EQ(general.chunkSize, 65536U);
    EXPECT_EQ(general.chunkCount, 16U);
    EXPECT_EQ(general.dmaRegistration, PoolSpec::DmaRegistration::NONE);

    const std::set<std::pair<std::string, std::string>> expectedBindings{{"camera/0/profile5", "camera0_hbm"},
                                                                         {"camera/1/profile5", "camera1_hbm"},
                                                                         {"camera/2/profile5", "camera2_hbm"}};
    const std::set<std::string> expectedPools{"camera0_hbm", "camera1_hbm", "camera2_hbm"};
    std::set<std::pair<std::string, std::string>> configuredBindings;
    for (const auto& topic : result.config.topics) {
        configuredBindings.emplace(topic.name, topic.pool);
    }
    EXPECT_EQ(configuredBindings, expectedBindings);

    std::set<std::string> configuredPools;
    for (const auto& pool : result.config.pools) {
        if (pool.kind == PayloadPoolKind::GENERAL) {
            continue;
        }
        configuredPools.insert(pool.name);
        EXPECT_EQ(pool.kind, PayloadPoolKind::SPECIALIZED);
        EXPECT_EQ(pool.payloadMemoryDomain, PayloadMemoryDomain::NPU_HBM);
        EXPECT_EQ(pool.sharingMethod, PayloadMemorySharingMethod::CANN_IPC);
        EXPECT_EQ(pool.deviceId, 0U);
        EXPECT_EQ(pool.chunkSize, 458752U);
        EXPECT_EQ(pool.chunkCount, 8U);
        EXPECT_EQ(pool.alignment, 64U);
        EXPECT_EQ(pool.allocationAlignment, 8388608U);
        EXPECT_EQ(pool.dmaRegistration, PoolSpec::DmaRegistration::ASCEND_P2P);
    }
    EXPECT_EQ(configuredPools, expectedPools);
}

TEST(RoudiConfigTest, LoadsKernelBackendAndRejectsInvalidLimits)
{
    const std::string pool = R"(
[[pools]]
name = "general"
kind = "general"
chunk_size = 65536
chunk_count = )";
    TemporaryConfig good{"[broker]\nmanagement_backend = \"kernel\"\n" + pool + "16\nallocation_alignment = 2097152\n"};
    const auto loaded = LoadBrokerConfig(good.Path());
    ASSERT_FALSE(loaded.hasError) << loaded.error;
    EXPECT_TRUE(loaded.config.broker.kernelManagement);
    EXPECT_EQ(loaded.config.pools[0].allocationAlignment, 2097152U);
    TemporaryConfig tooMany{"[broker]\nmanagement_backend = \"kernel\"\n" + pool + "65\n"};
    EXPECT_TRUE(LoadBrokerConfig(tooMany.Path()).hasError);
    TemporaryConfig badAlign{pool + "16\nallocation_alignment = 3\n"};
    EXPECT_TRUE(LoadBrokerConfig(badAlign.Path()).hasError);
    TemporaryConfig badBackend{"[broker]\nmanagement_backend = \"wrong\"\n" + pool + "16\n"};
    EXPECT_TRUE(LoadBrokerConfig(badBackend.Path()).hasError);
}

TEST(RoudiConfigTest, HardwareConfigurationBelongsToDataManager)
{
    const std::string config = R"([broker]
management_backend = "kernel"
[[pools]]
name = "camera"
kind = "specialized"
chunk_size = 458752
chunk_count = 8
payload_memory_domain = "npu_hbm"
sharing_method = "cann"
device_id = 0
alignment = 64
allocation_alignment = 2097152
[[topics]]
name = "camera/0/profile5"
pool = "camera"
)";
    TemporaryConfig good{config};
    const auto loaded = LoadBrokerConfig(good.Path());
    ASSERT_FALSE(loaded.hasError) << loaded.error;
    auto bad = config;
    bad.insert(bad.find("[[topics]]"), "qdma_queue_id = 0\n");
    TemporaryConfig hardwareField{bad};
    EXPECT_TRUE(LoadBrokerConfig(hardwareField.Path()).hasError);
}

TEST(RoudiConfigTest, EagerPageRegistrationRequiresKernelCannHbm)
{
    const std::string config = R"([broker]
management_backend = "kernel"
[[pools]]
name = "camera"
kind = "specialized"
chunk_size = 458752
chunk_count = 8
payload_memory_domain = "npu_hbm"
sharing_method = "cann"
device_id = 0
dma_registration = "ascend_p2p"
[[topics]]
name = "camera/registered"
pool = "camera"
)";
    TemporaryConfig good{config};
    auto loaded = LoadBrokerConfig(good.Path());
    ASSERT_FALSE(loaded.hasError) << loaded.error;
    EXPECT_EQ(loaded.config.pools[0].dmaRegistration, PoolSpec::DmaRegistration::ASCEND_P2P);
    for (const auto& change : std::vector<std::pair<std::string, std::string>>{
             {"kernel", "shm"}, {"cann", "devmm_p2p"}, {"ascend_p2p", "unknown"}}) {
        auto bad = config;
        bad.replace(bad.find(change.first), change.first.size(), change.second);
        TemporaryConfig rejected{bad};
        EXPECT_TRUE(LoadBrokerConfig(rejected.Path()).hasError);
    }
    TemporaryConfig cpu{R"([broker]
management_backend = "kernel"
[[pools]]
name = "cpu"
kind = "general"
chunk_size = 65536
chunk_count = 8
dma_registration = "ascend_p2p"
)"};
    EXPECT_TRUE(LoadBrokerConfig(cpu.Path()).hasError);
}

TEST(RoudiConfigTest, CpuPageRegistrationRequiresKernelSpecializedPosixPool)
{
    const std::string config = R"([broker]
management_backend = "kernel"
[[pools]]
name = "motor"
kind = "specialized"
chunk_size = 4096
chunk_count = 8
payload_memory_domain = "cpu_shm"
sharing_method = "posix_shm"
alignment = 4096
allocation_alignment = 4096
dma_registration = "cpu_pages"
[[topics]]
name = "motor/3/snapshot"
pool = "motor"
)";
    TemporaryConfig good{config};
    const auto loaded = LoadBrokerConfig(good.Path());
    ASSERT_FALSE(loaded.hasError) << loaded.error;
    EXPECT_EQ(loaded.config.pools[0].dmaRegistration, PoolSpec::DmaRegistration::CPU_PAGES);
    for (const auto& change :
         std::vector<std::pair<std::string, std::string>>{{"kernel", "shm"},
                                                          {"specialized", "general"},
                                                          {"chunk_size = 4096", "chunk_size = 160"},
                                                          {"\nalignment = 4096", "\nalignment = 64"},
                                                          {"allocation_alignment = 4096", "allocation_alignment = 64"},
                                                          {"cpu_shm", "npu_hbm"},
                                                          {"posix_shm", "cann"}}) {
        auto bad = config;
        bad.replace(bad.find(change.first), change.first.size(), change.second);
        TemporaryConfig rejected{bad};
        EXPECT_TRUE(LoadBrokerConfig(rejected.Path()).hasError) << change.first;
    }
}

} // namespace
