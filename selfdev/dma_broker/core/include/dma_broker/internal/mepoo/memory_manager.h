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

#ifndef DMA_BROKER_INTERNAL_MEPOO_MEMORY_MANAGER_HPP
#define DMA_BROKER_INTERNAL_MEPOO_MEMORY_MANAGER_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/mepoo/mem_pool.h"
#include "dma_broker/internal/mepoo/shm_segment.h"
#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"
#include "dma_broker/internal/memory/payload_pool_provider_registry.h"
#include "dma_broker/internal/popo/building_blocks/publisher_loan_result.h"
#include "dma_broker/mepoo/payload_pool_status.h"
#include "dma_broker/mepoo/chunk_settings.h"
#include "dma_broker/roudi/roudi_config.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

class PortRegistry;
class ChunkDistributor;
class ChunkReceiver;
class ChunkSender;
class RpcChunkReceiver;
class RpcChunkSender;
class WaitSetNotifier;
class PublisherPortUser;
class PublisherRegistry;
class RuntimeReclaimer;
class SubscriberRegistry;
class TopicRegistry;
class KernelPoolOwners;

// Iceoryx-inspired owner of the mepoo area. It owns the shm segment and a
// set of fixed-size MemPool views, while MemPool itself only manages chunks
// inside one pool.
class MemoryManager {
public:
    // Create-mode constructor. Allocates and lays out the shm segment from cfg.
    MemoryManager(std::string shmName, const BrokerConfig& cfg,
                  PayloadPoolProviderRegistry* providers = nullptr) noexcept;

    // Open-existing constructor. Maps an already-laid-out segment.
    explicit MemoryManager(std::string shmName) noexcept;
    MemoryManager(std::string shmName, std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager) noexcept;

    ~MemoryManager() noexcept;

    MemoryManager(const MemoryManager&) = delete;
    MemoryManager& operator=(const MemoryManager&) = delete;
    MemoryManager(MemoryManager&&) = delete;
    MemoryManager& operator=(MemoryManager&&) = delete;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;
    SharedState* State() noexcept;
    const SharedState* State() const noexcept;
    bool KernelManaged() const noexcept;
    const std::string& ControlShmName() const noexcept { return shmName_; }
    void* OwnerPayloadAddress(uint32_t poolId) const noexcept;

    PublisherLoanResult GetChunk(uint32_t poolId) noexcept;
    bool FreeChunk(ChunkHeader& chunk) noexcept;
    bool ReleaseRef(const ChunkRef& ref) noexcept;

    PayloadMemoryInfo GetPayloadMemoryInfo(ChunkHeader& chunk) noexcept;
    PayloadMemoryInfo GetPayloadMemoryInfo(const ChunkRef& ref) noexcept;
    const uint8_t* Payload(const ChunkRef& ref) const noexcept;
    const ChunkHeader* Header(const ChunkRef& ref) const noexcept;
    bool ResolveChunkRef(const void* payloadAddress, ChunkRef& ref) const noexcept;
    std::shared_ptr<PayloadPoolMappingManager> GetPayloadPoolMappingManager() noexcept;
    const PayloadPoolState* GetPayloadPoolState(uint32_t poolId) const noexcept;
    PayloadMemoryDomain GetPayloadMemoryDomain(uint32_t poolId) const noexcept;
    PayloadMemoryDomain GetPayloadMemoryDomain(const ChunkRef& ref) const noexcept;
    PayloadPoolDescriptor GetPayloadPoolDescriptor(uint32_t poolId) const noexcept;

    uint32_t GetNumberOfMemPools() const noexcept;
    PayloadPoolStatus GetPayloadPoolStatus(uint32_t poolId) const noexcept;
    bool KernelPoolsIdle() const noexcept;
    bool AuthorizeDeviceAccess(uint32_t poolId, uint32_t topicId, uint32_t processId, uint64_t localAddress,
                               uint64_t bytes, std::string& error) noexcept;
    bool RevokeDeviceAccess(uint32_t poolId, std::string& error) noexcept;

    MemPool* GetMemPool(uint32_t poolId) noexcept;
    const MemPool* GetMemPool(uint32_t poolId) const noexcept;

private:
    friend class PortRegistry;
    friend class ChunkDistributor;
    friend class ChunkReceiver;
    friend class ChunkSender;
    friend class RpcChunkReceiver;
    friend class RpcChunkSender;
    friend class WaitSetNotifier;
    friend class PublisherPortUser;
    friend class PublisherRegistry;
    friend class RuntimeReclaimer;
    friend class SubscriberRegistry;
    friend class TopicRegistry;

    void LayoutMepooFromConfig(const BrokerConfig& cfg) noexcept;
    bool InitializePayloadPools(const BrokerConfig& cfg) noexcept;
    bool InitializeProviders(const BrokerConfig& cfg) noexcept;
    bool InitializeKernelPools(const BrokerConfig& config) noexcept;
    void CreateKernelPool(uint32_t pool, PoolSpec::DmaRegistration registration);
    bool EnsurePayloadPoolMappingManager() noexcept;
    bool OpenCpuPayloadPoolMappings() noexcept;
    void ConfigureMemPools() noexcept;
    void InitializeChunks() noexcept;

    ChunkHeader* HeaderAt(uint32_t poolId, uint32_t chunkId) noexcept;
    const ChunkHeader* HeaderAt(uint32_t poolId, uint32_t chunkId) const noexcept;
    ChunkManagement* GetChunkManagement(uint32_t managementId) noexcept;
    const ChunkManagement* GetChunkManagement(uint32_t managementId) const noexcept;
    ChunkManagement* ManagementFor(const ChunkHeader& chunk) noexcept;
    const ChunkManagement* ManagementFor(const ChunkHeader& chunk) const noexcept;
    ChunkManagement* ManagementFor(const ChunkRef& ref) noexcept;
    const ChunkManagement* ManagementFor(const ChunkRef& ref) const noexcept;
    uint32_t ManagementIdFor(uint32_t poolId, uint32_t chunkId) const noexcept;
    PayloadPoolMapping* PayloadMapping(uint32_t poolId) noexcept;
    const PayloadPoolMapping* PayloadMapping(uint32_t poolId) const noexcept;
    static PayloadPoolMappingConfig PayloadMappingConfig(const PayloadPoolState& meta) noexcept;
    PublisherLoanResult SuccessfulLoan(ChunkHeader* header) noexcept;

    bool LockPool(uint32_t poolId) noexcept;
    void UnlockPool(uint32_t poolId) noexcept;
    bool FreeChunkWithPoolLock(ChunkHeader& chunk) noexcept;
    bool ReleaseRefWithPoolLock(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept;

    PublisherLoanResult GetChunkLocked(uint32_t poolId) noexcept;
    bool FreeChunkLocked(ChunkHeader& chunk) noexcept;
    bool RetainRefLocked(const ChunkRef& ref) noexcept;
    bool ReleasePublishHoldLocked(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept;
    bool ReleaseRefLocked(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept;

    PublisherLoanResult LoanFromSpecializedPool(uint32_t poolId, const ChunkSettings& settings,
                                                const LoanContext& context) noexcept;
    PublisherLoanResult GetChunkForSender(const ChunkSettings& settings, PayloadPoolKind allocationKind,
                                          uint32_t specializedPoolId, const LoanContext& context) noexcept;
    static void CopyString(char* destination, uint32_t capacity, const std::string& source) noexcept;
    static uint64_t NowNs() noexcept;
    static size_t RequiredSegmentSize(const BrokerConfig& cfg) noexcept;

    std::string shmName_;
    ShmSegment segment_;
    std::unique_ptr<PayloadPoolProviderRegistry> ownedProviderRegistry_;
    PayloadPoolProviderRegistry* providerRegistry_{nullptr};
    std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager_;
    std::array<MemPool, MAX_POOLS> memPools_{};
    std::unique_ptr<KernelPoolOwners> kernelOwners_;
    std::string error_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_MEMORY_MANAGER_HPP
