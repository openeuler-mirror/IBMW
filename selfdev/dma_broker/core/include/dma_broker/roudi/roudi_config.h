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

#ifndef DMA_BROKER_ROUDI_ROUDI_CONFIG_HPP
#define DMA_BROKER_ROUDI_ROUDI_CONFIG_HPP

#include "dma_broker/mepoo/payload_pool_kind.h"
#include "dma_broker/mepoo/payload_memory_domain.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dma_broker {
struct BrokerOptions {
    bool kernelManagement{false};
    bool allowLargerPoolFallback{false};
    uint32_t defaultMaxHeldPerSubscriber{8U};
};

struct PoolSpec {
    enum class DmaRegistration { NONE, ASCEND_P2P, CPU_PAGES };
    std::string name;
    PayloadPoolKind kind{PayloadPoolKind::GENERAL};
    uint32_t chunkSize{0U};
    uint32_t chunkCount{0U};
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::NONE};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t alignment{0U};
    uint32_t allocationAlignment{0U};
    DmaRegistration dmaRegistration{DmaRegistration::NONE};
    bool kindSet{false};
    bool payloadMemoryDomainSet{false};
    bool sharingMethodSet{false};
};

struct TopicSpec {
    std::string name;
    std::string pool;
    std::string rosType;
};

struct BrokerConfig {
    BrokerOptions broker;
    std::vector<PoolSpec> pools;
    std::vector<TopicSpec> topics;
};

struct ConfigLoadResult {
    bool hasError{false};
    BrokerConfig config;
    std::string error;
};

// Loads broker configuration from a TOML file. Supports a small subset of TOML:
//   - [broker] table
//   - [[arrays-of-tables]] section headers (only "pools" and "topics")
//   - key = "string"
//   - key = integer (with optional '_' digit separators)
//   - key = true/false
//   - # line comments
//
// Validation:
//   - pool names are unique and non-empty
//   - chunk_size > 0 and chunk_count > 0 for every pool
//   - topic names are unique and non-empty
//   - every pool has an explicit kind = "general" or "specialized"
//   - every topic.pool references one specialized pool
//   - legacy configs may use memory_domain as an alias for payload_memory_domain
//   - legacy CPU pools may omit sharing_method; runtime metadata normalizes it
//     to sharing_method="posix_shm"
//   - NPU pools are specialized and require sharing_method plus device_id
ConfigLoadResult LoadBrokerConfig(const std::string& path) noexcept;

} // namespace dma_broker

#endif // DMA_BROKER_ROUDI_ROUDI_CONFIG_HPP
