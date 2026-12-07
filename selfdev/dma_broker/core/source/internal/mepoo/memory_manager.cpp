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

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/memory/cpu/cpu_shm_payload_pool_provider.h"
#include "dma_broker/internal/roudi/shared_state_initializer.h"
#include "dma_broker/internal/kernel/backend.h"
#include <cstdio>

#if defined(DMA_BROKER_HAS_CANN)
#include "dma_broker/internal/memory/cann/cann_hbm_payload_pool_provider.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace dma_broker {
namespace {
constexpr size_t REGION_ALIGN = 64U;
constexpr uint32_t CPU_PAYLOAD_ALIGN = 64U;

size_t AlignUp(size_t value, size_t alignment) noexcept
{
    return (value + (alignment - 1U)) & ~(alignment - 1U);
}

uint32_t TotalChunkCount(const BrokerConfig& cfg) noexcept
{
    uint32_t total = 0U;
    for (const auto& pool : cfg.pools) {
        if (pool.chunkCount > MAX_TOTAL_CHUNKS - total) {
            return MAX_TOTAL_CHUNKS + 1U;
        }
        total += pool.chunkCount;
    }
    return total;
}

bool IsPowerOfTwo(uint32_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

bool PoolFitsSettings(const PayloadPoolState& meta, const ChunkSettings& settings) noexcept
{
    if (settings.payloadSize > meta.payloadCapacity || settings.payloadAlignment == 0U) {
        return false;
    }
    return meta.alignment != 0U && meta.alignment % settings.payloadAlignment == 0U &&
           meta.payloadStrideBytes % settings.payloadAlignment == 0U;
}

#if defined(DMA_BROKER_HAS_CANN)
bool ConfigurationUsesSharingMethod(const BrokerConfig& cfg, PayloadMemorySharingMethod sharingMethod) noexcept
{
    return std::any_of(cfg.pools.begin(), cfg.pools.end(), [sharingMethod](const PoolSpec& pool) {
        const auto configuredMethod = pool.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                          ? PayloadMemorySharingMethod::POSIX_SHM
                                          : pool.sharingMethod;
        return configuredMethod == sharingMethod;
    });
}
#endif
} // namespace

size_t MemoryManager::RequiredSegmentSize(const BrokerConfig& cfg) noexcept
{
    (void)cfg;
    return AlignUp(sizeof(SharedState), REGION_ALIGN);
}

MemoryManager::MemoryManager(std::string shmName, const BrokerConfig& cfg,
                             PayloadPoolProviderRegistry* providers) noexcept
    : shmName_(std::move(shmName)), providerRegistry_(providers)
{
    if (cfg.pools.size() > MAX_POOLS) {
        error_ = "config declares more pools than MAX_POOLS";
        return;
    }
    if (cfg.topics.size() > MAX_TOPICS) {
        error_ = "config declares more topics than MAX_TOPICS";
        return;
    }
    if (TotalChunkCount(cfg) > MAX_TOTAL_CHUNKS) {
        error_ = "config declares more chunks than MAX_TOTAL_CHUNKS";
        return;
    }

    if (!InitializeProviders(cfg)) {
        return;
    }

    const size_t totalSize = RequiredSegmentSize(cfg);
    if (!segment_.Create(shmName_, totalSize)) {
        error_ = segment_.Error();
        return;
    }

    new (State()) SharedState{};
    State()->totalShmSize = totalSize;
    InitializeSharedStateSyncPrimitives(*State());
    LayoutMepooFromConfig(cfg);
    State()->mepoo.reservedMepooState = cfg.broker.kernelManagement ? 1U : 0U;
    if (!InitializePayloadPools(cfg)) {
        return;
    }
    if (!EnsurePayloadPoolMappingManager()) {
        return;
    }
    if (!OpenCpuPayloadPoolMappings()) {
        return;
    }
    InitializePopoStateFromConfig(*State(), cfg);
    ConfigureMemPools();
    InitializeChunks();
    if (KernelManaged() && !InitializeKernelPools(cfg)) {
        return;
    }
    State()->magic = SHARED_STATE_MAGIC;
    State()->version = SHARED_STATE_VERSION;
}

bool MemoryManager::InitializeProviders(const BrokerConfig& cfg) noexcept
{
    if (!providerRegistry_) {
        ownedProviderRegistry_ =
            std::unique_ptr<PayloadPoolProviderRegistry>{new (std::nothrow) PayloadPoolProviderRegistry};
        if (!ownedProviderRegistry_) {
            error_ = "failed to allocate payload pool provider registry";
            return false;
        }
        providerRegistry_ = ownedProviderRegistry_.get();
    }

    std::string providerError;
    if (!providerRegistry_->HasProvider(PayloadMemorySharingMethod::POSIX_SHM)) {
        auto cpuProvider = std::unique_ptr<PayloadPoolProvider>{new (std::nothrow) CpuShmPayloadPoolProvider{shmName_}};
        if (!cpuProvider || !providerRegistry_->RegisterProvider(std::move(cpuProvider), providerError)) {
            error_ = "failed to register CPU SHM payload pool provider: " + providerError;
            return false;
        }
    }

#if defined(DMA_BROKER_HAS_CANN)
    if (ConfigurationUsesSharingMethod(cfg, PayloadMemorySharingMethod::CANN_IPC) &&
        !providerRegistry_->HasProvider(PayloadMemorySharingMethod::CANN_IPC)) {
        auto cannProvider = std::unique_ptr<PayloadPoolProvider>{new (std::nothrow) CannHbmPayloadPoolProvider};
        if (!cannProvider || !providerRegistry_->RegisterProvider(std::move(cannProvider), providerError)) {
            error_ = "failed to register CANN HBM payload pool provider: " + providerError;
            return false;
        }
    }
#endif

    if (!providerRegistry_->ValidateConfiguredProviders(cfg, providerError)) {
        error_ = "failed to configure payload pool provider: " + providerError;
        return false;
    }
    return true;
}

MemoryManager::MemoryManager(std::string shmName) noexcept : MemoryManager(std::move(shmName), nullptr) {}

MemoryManager::MemoryManager(std::string shmName,
                             std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager) noexcept
    : shmName_(std::move(shmName)), payloadPoolMappingManager_(std::move(payloadPoolMappingManager))
{
    if (!segment_.Open(shmName_)) {
        error_ = segment_.Error();
        return;
    }
    if (State()->magic != SHARED_STATE_MAGIC || State()->version != SHARED_STATE_VERSION) {
        error_ = "shared memory exists but does not look like a dma-broker pool of this version";
        segment_.Close();
        return;
    }
    if (State()->totalShmSize != segment_.MappedSize()) {
        error_ = "shared memory size does not match SharedState::total_shm_size";
        segment_.Close();
        return;
    }
    if (!EnsurePayloadPoolMappingManager() || !OpenCpuPayloadPoolMappings()) {
        segment_.Close();
        return;
    }
    ConfigureMemPools();
}

bool MemoryManager::IsValid() const noexcept
{
    return segment_.IsValid() && error_.empty();
}

MemoryManager::~MemoryManager() noexcept
{
    if (kernelOwners_ && !kernelOwners_->Destroy()) {
        std::fprintf(
            stderr,
            "dma_broker: busy kernel pool retained; stop DMA and return all references before owner shutdown\n");
        if (providerRegistry_) {
            providerRegistry_->PreservePools();
        }
    }
}

bool MemoryManager::KernelManaged() const noexcept
{
    return State() && State()->mepoo.reservedMepooState == 1U;
}

bool MemoryManager::KernelPoolsIdle() const noexcept
{
    if (!kernelOwners_) {
        return true;
    }
    try {
        for (const auto& control : kernelOwners_->controls) {
            const auto status = control->Status();
            DbDeviceStatus device{};
            control->Call(DB_DEVICE_STATUS, &device);
            if (status.references || status.loaned || status.quarantined || status.subscribers || device.authorized ||
                device.attached) {
                return false;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool MemoryManager::AuthorizeDeviceAccess(uint32_t poolId, uint32_t topicId, uint32_t processId, uint64_t localAddress,
                                          uint64_t bytes, std::string& error) noexcept
{
    try {
        if (!kernelOwners_ || poolId >= kernelOwners_->controls.size()) {
            throw std::runtime_error("device access requires a kernel-managed pool owner");
        }
        DbDeviceAccess access{DB_ABI, processId, topicId, 0, localAddress, bytes};
        kernelOwners_->controls[poolId]->Call(DB_AUTHORIZE_DEVICE, &access);
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool MemoryManager::RevokeDeviceAccess(uint32_t poolId, std::string& error) noexcept
{
    try {
        if (!kernelOwners_ || poolId >= kernelOwners_->controls.size()) {
            throw std::runtime_error("device access requires a kernel-managed pool owner");
        }
        kernelOwners_->controls[poolId]->Call(DB_REVOKE_DEVICE);
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

void* MemoryManager::OwnerPayloadAddress(uint32_t poolId) const noexcept
{
    const auto* meta = GetPayloadPoolState(poolId);
    if (!meta || !providerRegistry_) {
        return nullptr;
    }
    if (meta->payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM) {
        return providerRegistry_->OwnerAddress(meta->sharingMethod, poolId);
    }
    const auto* mapping = PayloadMapping(poolId);
    return mapping ? mapping->GetPayloadMemoryInfoByChunkId(0).payloadAddress : nullptr;
}

void MemoryManager::CreateKernelPool(uint32_t pool, PoolSpec::DmaRegistration registration)
{
    auto& meta = State()->mepoo.payloadPoolStates[pool];
    if (meta.chunkCount > DB_MAX_CHUNKS || meta.payloadStrideBytes > UINT32_MAX) {
        throw std::runtime_error("pool exceeds kernel ABI limits");
    }
    auto control = std::make_shared<kernel::Control>();
    DbPoolConfig cfg{};
    cfg.version = DB_ABI;
    cfg.ownerVa = reinterpret_cast<uintptr_t>(OwnerPayloadAddress(pool));
    cfg.allocationBytes = meta.payloadPoolSizeBytes;
    cfg.chunkBytes = static_cast<uint32_t>(meta.payloadStrideBytes);
    cfg.chunkCount = meta.chunkCount;
    cfg.deviceId = meta.deviceId;
    for (const auto& topic : State()->popo.topics) {
        if (topic.active && topic.specializedPoolId == pool) {
            cfg.topicId = topic.topicId;
            break;
        }
    }
    const auto name = shmName_ + ":" + std::to_string(pool);
    if (name.size() >= sizeof(cfg.topic)) {
        throw std::runtime_error("kernel pool name too long");
    }
    CopyString(cfg.topic, sizeof(cfg.topic), name);
    std::string key, error;
    if (!providerRegistry_->GetPoolAccessToken(meta.sharingMethod, pool, key, error)) {
        throw std::runtime_error(error);
    }
    if (key.size() >= sizeof(cfg.ipcName)) {
        throw std::runtime_error("kernel pool access token too long");
    }
    CopyString(cfg.ipcName, sizeof(cfg.ipcName), key);
    control->Call(DB_CREATE, &cfg);
    kernelOwners_->controls.push_back(std::move(control));
    meta.kernelPoolId = cfg.poolId;
    if (registration != PoolSpec::DmaRegistration::NONE) {
        kernelOwners_->controls.back()->Call(registration == PoolSpec::DmaRegistration::CPU_PAGES ? DB_REGISTER_CPU
                                                                                                  : DB_REGISTER_HBM);
        DbDmaStatus dma{};
        kernelOwners_->controls.back()->Call(DB_DMA_STATUS, &dma);
        if (!dma.registered || dma.invalidated) {
            throw std::runtime_error("DMA page registration unavailable");
        }
        std::fprintf(stderr, "POOL_DMA_READY pool=%u kernel_pool=%u page_size=%llu pages=%llu\n", pool, cfg.poolId,
                     static_cast<unsigned long long>(dma.pageSize), static_cast<unsigned long long>(dma.pageCount));
    }
}

bool MemoryManager::InitializeKernelPools(const BrokerConfig& config) noexcept
{
    try {
        kernelOwners_ = std::make_unique<KernelPoolOwners>();
        for (uint32_t pool = 0; pool < State()->mepoo.nPools; ++pool) {
            CreateKernelPool(pool, config.pools[pool].dmaRegistration);
        }
        return true;
    } catch (const std::exception& e) {
        error_ = std::string("kernel pool registration failed: ") + e.what();
        return false;
    }
}

const std::string& MemoryManager::Error() const noexcept
{
    return error_.empty() ? segment_.Error() : error_;
}

SharedState* MemoryManager::State() noexcept
{
    return segment_.State();
}

const SharedState* MemoryManager::State() const noexcept
{
    return segment_.State();
}

void MemoryManager::LayoutMepooFromConfig(const BrokerConfig& cfg) noexcept
{
    uint32_t managementCursor = 0U;

    auto& mepoo = State()->mepoo;
    mepoo.nPools = static_cast<uint32_t>(cfg.pools.size());
    mepoo.generalPoolCount = 0U;
    mepoo.allowLargerPoolFallback = cfg.broker.allowLargerPoolFallback ? 1U : 0U;
    for (auto& poolId : mepoo.generalPoolIds) {
        poolId = INVALID_POOL_ID;
    }
    for (uint32_t i = 0U; i < cfg.pools.size(); ++i) {
        const auto& spec = cfg.pools[i];
        auto& meta = mepoo.payloadPoolStates[i];
        meta.poolId = i;
        meta.kind = spec.kind;
        meta.payloadCapacity = spec.chunkSize;
        meta.chunkCount = spec.chunkCount;
        meta.managementStartIndex = managementCursor;
        meta.payloadMemoryDomain = spec.payloadMemoryDomain;
        meta.sharingMethod = spec.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                 ? PayloadMemorySharingMethod::POSIX_SHM
                                 : spec.sharingMethod;
        meta.deviceId = spec.deviceId;
        const auto* base = reinterpret_cast<const uint8_t*>(State());
        const auto* headerSlot = reinterpret_cast<const uint8_t*>(&mepoo.chunkHeaders[managementCursor]);
        meta.chunkSize = static_cast<uint32_t>(sizeof(ChunkHeaderSlot));
        meta.regionOffset = static_cast<uint64_t>(headerSlot - base);
        meta.alignment = spec.alignment;
        CopyString(meta.name, POOL_NAME_LENGTH, spec.name);
        meta.usedChunks.store(0U, std::memory_order_relaxed);
        meta.minFree.store(spec.chunkCount, std::memory_order_relaxed);
        meta.chunksLoaned.store(0U, std::memory_order_relaxed);
        meta.chunksDroppedLoanFail.store(0U, std::memory_order_relaxed);
        meta.chunksDroppedQueueFull.store(0U, std::memory_order_relaxed);
        meta.chunksReclaimed.store(0U, std::memory_order_relaxed);

        if (spec.kind == PayloadPoolKind::GENERAL) {
            mepoo.generalPoolIds[mepoo.generalPoolCount++] = i;
        }

        managementCursor += meta.chunkCount;
    }

    std::sort(mepoo.generalPoolIds, mepoo.generalPoolIds + mepoo.generalPoolCount,
              [&mepoo](uint32_t lhs, uint32_t rhs) {
                  return mepoo.payloadPoolStates[lhs].payloadCapacity < mepoo.payloadPoolStates[rhs].payloadCapacity;
              });
}

PayloadPoolMappingConfig MemoryManager::PayloadMappingConfig(const PayloadPoolState& meta) noexcept
{
    PayloadPoolMappingConfig config{};
    config.poolId = meta.poolId;
    config.payloadMemoryDomain = meta.payloadMemoryDomain;
    config.sharingMethod = meta.sharingMethod;
    config.deviceId = meta.deviceId;
    config.chunkCount = meta.chunkCount;
    config.alignment = meta.alignment;
    config.payloadCapacity = meta.payloadCapacity;
    config.payloadStrideBytes = meta.payloadStrideBytes;
    config.poolSizeBytes = meta.payloadPoolSizeBytes;
    return config;
}

bool MemoryManager::InitializePayloadPools(const BrokerConfig& cfg) noexcept
{
    if (!providerRegistry_) {
        error_ = "payload pool provider registry is unavailable";
        return false;
    }
    if (!State() || cfg.pools.size() != State()->mepoo.nPools) {
        error_ = "payload pool configuration does not match control metadata";
        return false;
    }

    for (uint32_t poolId = 0U; poolId < cfg.pools.size(); ++poolId) {
        const auto& spec = cfg.pools[poolId];
        PayloadPoolCreateInfo createInfo{};
        createInfo.poolId = poolId;
        createInfo.payloadMemoryDomain = spec.payloadMemoryDomain;
        createInfo.sharingMethod = spec.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                       ? PayloadMemorySharingMethod::POSIX_SHM
                                       : spec.sharingMethod;
        createInfo.deviceId = spec.deviceId;
        createInfo.chunkCount = spec.chunkCount;
        createInfo.alignment = spec.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                   ? std::max(CPU_PAYLOAD_ALIGN, spec.alignment)
                                   : spec.alignment;
        createInfo.payloadCapacity = spec.chunkSize;
        createInfo.allocationAlignment = spec.allocationAlignment;

        PayloadPoolDescriptor descriptor{};
        std::string error;
        if (!providerRegistry_->CreatePool(createInfo, descriptor, error)) {
            error_ = "failed to create payload pool '" + spec.name + "': " + error;
            return false;
        }

        auto& meta = State()->mepoo.payloadPoolStates[poolId];
        meta.payloadMemoryDomain = descriptor.payloadMemoryDomain;
        meta.sharingMethod = descriptor.sharingMethod;
        meta.deviceId = descriptor.deviceId;
        meta.payloadDescriptorId = descriptor.descriptorId;
        meta.alignment = descriptor.alignment;
        meta.payloadCapacity = static_cast<uint32_t>(descriptor.payloadCapacity);
        meta.payloadStrideBytes = descriptor.payloadStrideBytes;
        meta.payloadPoolSizeBytes = descriptor.poolSizeBytes;
    }
    return true;
}

bool MemoryManager::EnsurePayloadPoolMappingManager() noexcept
{
    if (payloadPoolMappingManager_) {
        return true;
    }
    try {
        payloadPoolMappingManager_ = std::make_shared<PayloadPoolMappingManager>();
    } catch (...) {
        error_ = "failed to allocate process payload pool mappings";
        return false;
    }
    return true;
}

bool MemoryManager::OpenCpuPayloadPoolMappings() noexcept
{
    if (!State() || State()->mepoo.nPools > MAX_POOLS || !payloadPoolMappingManager_) {
        error_ = "invalid pool count in shared control state";
        return false;
    }
    for (uint32_t poolId = 0U; poolId < State()->mepoo.nPools; ++poolId) {
        const auto& meta = State()->mepoo.payloadPoolStates[poolId];
        if (meta.payloadMemoryDomain != PayloadMemoryDomain::CPU_SHM) {
            continue;
        }
        std::string error;
        if (!payloadPoolMappingManager_->EnsureCpuPoolMapped(shmName_, PayloadMappingConfig(meta), error)) {
            error_ = "failed to open CPU payload pool '" + std::string{meta.name} + "': " + error;
            return false;
        }
    }
    return true;
}

void MemoryManager::ConfigureMemPools() noexcept
{
    auto* base = reinterpret_cast<uint8_t*>(State());
    for (uint32_t p = 0U; p < State()->mepoo.nPools; ++p) {
        auto& meta = State()->mepoo.payloadPoolStates[p];
        memPools_[p].Configure(base, &meta, &State()->mepoo.chunkManagement[meta.managementStartIndex]);
    }
}

void MemoryManager::InitializeChunks() noexcept
{
    for (uint32_t p = 0U; p < State()->mepoo.nPools; ++p) {
        auto& meta = State()->mepoo.payloadPoolStates[p];
        auto* pool = GetMemPool(p);
        if (!pool) {
            continue;
        }
        for (uint32_t c = 0U; c < meta.chunkCount; ++c) {
            auto* hdr = pool->HeaderAt(c);
            auto* management = pool->ManagementAt(c);
            if (!hdr || !management) {
                continue;
            }
            management->managementId = meta.managementStartIndex + c;
            management->poolId = p;
            management->chunkId = c;
            management->nextFreeChunkId = INVALID_CHUNK_ID;
            management->loanOwnerRuntimeId.store(INVALID_RUNTIME_ID, std::memory_order_relaxed);
            management->loanOwnerKind.store(static_cast<uint32_t>(LoanOwnerKind::NONE), std::memory_order_relaxed);
            management->loanOwnerEndpointId.store(UINT32_MAX, std::memory_order_relaxed);
            management->loanOwnerEndpointSlot.store(UINT32_MAX, std::memory_order_relaxed);
            management->state.store(static_cast<uint32_t>(ChunkState::FREE), std::memory_order_relaxed);
            management->refCount.store(0U, std::memory_order_relaxed);
            management->publishHoldActive.store(0U, std::memory_order_relaxed);

            new (hdr) ChunkHeader{};
            hdr->poolId = p;
            hdr->chunkId = c;
            hdr->payloadCapacity = meta.payloadCapacity;
        }
        if (!KernelManaged()) {
            pool->InitializeFreeList();
        }
    }
}

MemPool* MemoryManager::GetMemPool(uint32_t poolId) noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools) {
        return nullptr;
    }
    return &memPools_[poolId];
}

const MemPool* MemoryManager::GetMemPool(uint32_t poolId) const noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools) {
        return nullptr;
    }
    return &memPools_[poolId];
}

ChunkHeader* MemoryManager::HeaderAt(uint32_t poolId, uint32_t chunkId) noexcept
{
    auto* pool = GetMemPool(poolId);
    return pool ? pool->HeaderAt(chunkId) : nullptr;
}

const ChunkHeader* MemoryManager::HeaderAt(uint32_t poolId, uint32_t chunkId) const noexcept
{
    const auto* pool = GetMemPool(poolId);
    return pool ? pool->HeaderAt(chunkId) : nullptr;
}

ChunkManagement* MemoryManager::GetChunkManagement(uint32_t managementId) noexcept
{
    if (!State() || managementId >= MAX_TOTAL_CHUNKS) {
        return nullptr;
    }
    auto& management = State()->mepoo.chunkManagement[managementId];
    if (management.managementId != managementId || management.poolId >= State()->mepoo.nPools) {
        return nullptr;
    }
    return &management;
}

const ChunkManagement* MemoryManager::GetChunkManagement(uint32_t managementId) const noexcept
{
    if (!State() || managementId >= MAX_TOTAL_CHUNKS) {
        return nullptr;
    }
    const auto& management = State()->mepoo.chunkManagement[managementId];
    if (management.managementId != managementId || management.poolId >= State()->mepoo.nPools) {
        return nullptr;
    }
    return &management;
}

uint32_t MemoryManager::ManagementIdFor(uint32_t poolId, uint32_t chunkId) const noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools) {
        return INVALID_CHUNK_MANAGEMENT_ID;
    }
    const auto& meta = State()->mepoo.payloadPoolStates[poolId];
    if (chunkId >= meta.chunkCount) {
        return INVALID_CHUNK_MANAGEMENT_ID;
    }
    return meta.managementStartIndex + chunkId;
}

PayloadPoolMapping* MemoryManager::PayloadMapping(uint32_t poolId) noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools || poolId >= MAX_POOLS) {
        return nullptr;
    }
    return payloadPoolMappingManager_ ? payloadPoolMappingManager_->GetPoolMapping(poolId) : nullptr;
}

const PayloadPoolMapping* MemoryManager::PayloadMapping(uint32_t poolId) const noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools || poolId >= MAX_POOLS) {
        return nullptr;
    }
    return payloadPoolMappingManager_ ? payloadPoolMappingManager_->GetPoolMapping(poolId) : nullptr;
}

PublisherLoanResult MemoryManager::SuccessfulLoan(ChunkHeader* header) noexcept
{
    return header ? PublisherLoanResult{PublisherLoanError::OK, header, GetPayloadMemoryInfo(*header)}
                  : PublisherLoanResult{PublisherLoanError::OUT_OF_CHUNKS, nullptr};
}

ChunkManagement* MemoryManager::ManagementFor(const ChunkHeader& chunk) noexcept
{
    return GetChunkManagement(ManagementIdFor(chunk.poolId, chunk.chunkId));
}

const ChunkManagement* MemoryManager::ManagementFor(const ChunkHeader& chunk) const noexcept
{
    return GetChunkManagement(ManagementIdFor(chunk.poolId, chunk.chunkId));
}

ChunkManagement* MemoryManager::ManagementFor(const ChunkRef& ref) noexcept
{
    if (auto* management = GetChunkManagement(ref.managementId)) {
        return management;
    }
    return GetChunkManagement(ManagementIdFor(ref.poolId, ref.chunkId));
}

const ChunkManagement* MemoryManager::ManagementFor(const ChunkRef& ref) const noexcept
{
    if (const auto* management = GetChunkManagement(ref.managementId)) {
        return management;
    }
    return GetChunkManagement(ManagementIdFor(ref.poolId, ref.chunkId));
}

PublisherLoanResult MemoryManager::GetChunk(uint32_t poolId) noexcept
{
    if (!State()) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }

    return GetChunkLocked(poolId);
}

PublisherLoanResult MemoryManager::GetChunkLocked(uint32_t poolId) noexcept
{
    if (KernelManaged()) {
        return {PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }
    auto* pool = GetMemPool(poolId);
    if (!pool) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }

    auto* hdr = pool->GetChunk();
    if (!hdr) {
        return PublisherLoanResult{PublisherLoanError::OUT_OF_CHUNKS, nullptr};
    }
    return SuccessfulLoan(hdr);
}

PublisherLoanResult MemoryManager::LoanFromSpecializedPool(uint32_t poolId, const ChunkSettings& settings,
                                                           const LoanContext& context) noexcept
{
    auto* pool = GetMemPool(poolId);
    const auto* meta = pool ? pool->State() : nullptr;
    if (!pool || !meta || meta->kind != PayloadPoolKind::SPECIALIZED) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }
    if (!PoolFitsSettings(*meta, settings)) {
        return PublisherLoanResult{PublisherLoanError::PAYLOAD_TOO_LARGE, nullptr};
    }
    auto* header = pool->GetChunk(context);
    return SuccessfulLoan(header);
}

PublisherLoanResult MemoryManager::GetChunkForSender(const ChunkSettings& settings, PayloadPoolKind allocationKind,
                                                     uint32_t specializedPoolId, const LoanContext& context) noexcept
{
    if (KernelManaged()) {
        return {PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }
    auto* sharedState = State();
    if (!sharedState) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }
    if (!IsPowerOfTwo(settings.payloadAlignment)) {
        return PublisherLoanResult{PublisherLoanError::PAYLOAD_TOO_LARGE, nullptr};
    }

    if (allocationKind == PayloadPoolKind::SPECIALIZED) {
        return LoanFromSpecializedPool(specializedPoolId, settings, context);
    }

    if (allocationKind != PayloadPoolKind::GENERAL || sharedState->mepoo.generalPoolCount == 0U) {
        return PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
    }

    bool foundFittingPool = false;
    for (uint32_t i = 0U; i < sharedState->mepoo.generalPoolCount; ++i) {
        const uint32_t poolId = sharedState->mepoo.generalPoolIds[i];
        auto* pool = GetMemPool(poolId);
        const auto* meta = pool ? pool->State() : nullptr;
        if (!pool || !meta || meta->kind != PayloadPoolKind::GENERAL || !PoolFitsSettings(*meta, settings)) {
            continue;
        }

        foundFittingPool = true;
        if (auto* header = pool->GetChunk(context)) {
            return SuccessfulLoan(header);
        }
        if (sharedState->mepoo.allowLargerPoolFallback == 0U) {
            return PublisherLoanResult{PublisherLoanError::OUT_OF_CHUNKS, nullptr};
        }
    }

    return foundFittingPool ? PublisherLoanResult{PublisherLoanError::OUT_OF_CHUNKS, nullptr}
                            : PublisherLoanResult{PublisherLoanError::PAYLOAD_TOO_LARGE, nullptr};
}

bool MemoryManager::FreeChunk(ChunkHeader& chunk) noexcept
{
    if (!State()) {
        return false;
    }

    return FreeChunkLocked(chunk);
}

bool MemoryManager::FreeChunkLocked(ChunkHeader& chunk) noexcept
{
    auto* management = ManagementFor(chunk);
    auto* pool = management ? GetMemPool(management->poolId) : nullptr;
    if (pool) {
        return pool->FreeChunk(chunk, *management);
    }
    return false;
}

bool MemoryManager::ReleaseRef(const ChunkRef& ref) noexcept
{
    if (!State()) {
        return false;
    }

    bool wasFreed = false;
    return ReleaseRefLocked(ref, false, wasFreed);
}

bool MemoryManager::ReleaseRefLocked(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept
{
    auto* management = ManagementFor(ref);
    auto* pool = management ? GetMemPool(management->poolId) : nullptr;
    if (!pool) {
        wasFreed = false;
        return false;
    }
    return pool->ReleaseRef(ref, *management, countReclaimed, wasFreed);
}

bool MemoryManager::RetainRefLocked(const ChunkRef& ref) noexcept
{
    auto* management = ManagementFor(ref);
    auto* pool = management ? GetMemPool(management->poolId) : nullptr;
    if (!pool) {
        return false;
    }
    return pool->RetainRef(*management);
}

bool MemoryManager::ReleasePublishHoldLocked(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept
{
    auto* management = ManagementFor(ref);
    auto* pool = management ? GetMemPool(management->poolId) : nullptr;
    if (!pool) {
        wasFreed = false;
        return false;
    }
    return pool->ReleasePublishHold(*management, countReclaimed, wasFreed);
}

bool MemoryManager::LockPool(uint32_t poolId) noexcept
{
    auto* pool = GetMemPool(poolId);
    auto* meta = pool ? pool->State() : nullptr;
    if (!meta) {
        return false;
    }
    pthread_mutex_lock(&meta->mutex);
    return true;
}

void MemoryManager::UnlockPool(uint32_t poolId) noexcept
{
    auto* pool = GetMemPool(poolId);
    auto* meta = pool ? pool->State() : nullptr;
    if (meta) {
        pthread_mutex_unlock(&meta->mutex);
    }
}

bool MemoryManager::FreeChunkWithPoolLock(ChunkHeader& chunk) noexcept
{
    auto* management = ManagementFor(chunk);
    if (!management || !LockPool(management->poolId)) {
        return false;
    }
    const bool freed = FreeChunkLocked(chunk);
    UnlockPool(management->poolId);
    return freed;
}

bool MemoryManager::ReleaseRefWithPoolLock(const ChunkRef& ref, bool countReclaimed, bool& wasFreed) noexcept
{
    wasFreed = false;
    auto* management = ManagementFor(ref);
    if (!management || !LockPool(management->poolId)) {
        return false;
    }
    const uint32_t poolId = management->poolId;
    const bool released = ReleaseRefLocked(ref, countReclaimed, wasFreed);
    UnlockPool(poolId);
    return released;
}

PayloadMemoryInfo MemoryManager::GetPayloadMemoryInfo(ChunkHeader& chunk) noexcept
{
    const auto* meta = GetPayloadPoolState(chunk.poolId);
    const auto* mapping = PayloadMapping(chunk.poolId);
    if (!meta || !mapping || chunk.chunkId >= meta->chunkCount) {
        return {};
    }
    const auto payloadInfo = mapping->GetPayloadMemoryInfoByChunkId(chunk.chunkId);
    if (!payloadInfo.HasPayloadAddress() || payloadInfo.capacityBytes != meta->payloadCapacity ||
        payloadInfo.payloadMemoryDomain != meta->payloadMemoryDomain || payloadInfo.deviceId != meta->deviceId) {
        return {};
    }
    return payloadInfo;
}

PayloadMemoryInfo MemoryManager::GetPayloadMemoryInfo(const ChunkRef& ref) noexcept
{
    auto* management = ManagementFor(ref);
    auto* hdr = management ? HeaderAt(management->poolId, management->chunkId) : nullptr;
    return hdr ? GetPayloadMemoryInfo(*hdr) : PayloadMemoryInfo{};
}

const uint8_t* MemoryManager::Payload(const ChunkRef& ref) const noexcept
{
    const auto* management = ManagementFor(ref);
    const auto* mapping = management ? PayloadMapping(management->poolId) : nullptr;
    const auto payloadInfo =
        mapping ? mapping->GetPayloadMemoryInfoByChunkId(management->chunkId) : PayloadMemoryInfo{};
    return payloadInfo.CanCpuAccessDirectly() ? static_cast<const uint8_t*>(payloadInfo.payloadAddress) : nullptr;
}

const ChunkHeader* MemoryManager::Header(const ChunkRef& ref) const noexcept
{
    const auto* management = ManagementFor(ref);
    return management ? HeaderAt(management->poolId, management->chunkId) : nullptr;
}

namespace {
bool MappingMatchesPool(const PayloadPoolMappingConfig& config, const PayloadPoolState& meta, uint32_t poolId) noexcept
{
    return meta.poolId == poolId && config.poolId == poolId && config.payloadMemoryDomain == meta.payloadMemoryDomain &&
           config.sharingMethod == meta.sharingMethod && config.deviceId == meta.deviceId &&
           config.chunkCount == meta.chunkCount && config.payloadCapacity == meta.payloadCapacity &&
           config.payloadStrideBytes == meta.payloadStrideBytes;
}

bool PayloadMatchesPool(const PayloadMemoryInfo& payloadInfo, const PayloadPoolState& meta,
                        const void* address) noexcept
{
    return payloadInfo.HasPayloadAddress() && payloadInfo.payloadAddress == address &&
           payloadInfo.capacityBytes == meta.payloadCapacity &&
           payloadInfo.payloadMemoryDomain == meta.payloadMemoryDomain && payloadInfo.deviceId == meta.deviceId;
}

bool ChunkMatchesPool(const ChunkHeader* header, const ChunkManagement* management, const PayloadPoolState& meta,
                      uint32_t poolId, uint32_t chunkId) noexcept
{
    return header && management && header->poolId == poolId && header->chunkId == chunkId &&
           header->payloadCapacity == meta.payloadCapacity && header->payloadSize <= header->payloadCapacity &&
           management->poolId == poolId && management->chunkId == chunkId;
}
} // namespace

bool MemoryManager::ResolveChunkRef(const void* payloadAddress, ChunkRef& ref) const noexcept
{
    ref = ChunkRef{};
    if (!payloadAddress || !State()) {
        return false;
    }

    const uint32_t poolCount = State()->mepoo.nPools;
    if (poolCount > MAX_POOLS) {
        return false;
    }
    for (uint32_t poolId = 0U; poolId < poolCount; ++poolId) {
        const auto& meta = State()->mepoo.payloadPoolStates[poolId];
        const auto* mapping = PayloadMapping(poolId);
        uint32_t chunkId = INVALID_CHUNK_ID;
        if (!mapping || !mapping->TryGetChunkIdByPayloadAddress(payloadAddress, chunkId)) {
            continue;
        }
        const auto payloadInfo = mapping->GetPayloadMemoryInfoByChunkId(chunkId);
        const auto& config = mapping->Config();
        const auto* header = HeaderAt(poolId, chunkId);
        const uint32_t managementId = ManagementIdFor(poolId, chunkId);
        const auto* management = GetChunkManagement(managementId);
        if (!MappingMatchesPool(config, meta, poolId) || !PayloadMatchesPool(payloadInfo, meta, payloadAddress) ||
            !ChunkMatchesPool(header, management, meta, poolId, chunkId)) {
            return false;
        }
        ref = ChunkRef{managementId, poolId, chunkId, header->payloadSize, header->sequence};
        return true;
    }
    return false;
}

std::shared_ptr<PayloadPoolMappingManager> MemoryManager::GetPayloadPoolMappingManager() noexcept
{
    return payloadPoolMappingManager_;
}

const PayloadPoolState* MemoryManager::GetPayloadPoolState(uint32_t poolId) const noexcept
{
    if (!State() || poolId >= State()->mepoo.nPools) {
        return nullptr;
    }
    const auto& meta = State()->mepoo.payloadPoolStates[poolId];
    return meta.poolId == poolId ? &meta : nullptr;
}

PayloadMemoryDomain MemoryManager::GetPayloadMemoryDomain(uint32_t poolId) const noexcept
{
    const auto* meta = GetPayloadPoolState(poolId);
    return meta ? meta->payloadMemoryDomain : PayloadMemoryDomain::CPU_SHM;
}

PayloadMemoryDomain MemoryManager::GetPayloadMemoryDomain(const ChunkRef& ref) const noexcept
{
    const auto* management = ManagementFor(ref);
    return management ? GetPayloadMemoryDomain(management->poolId) : PayloadMemoryDomain::CPU_SHM;
}

PayloadPoolDescriptor MemoryManager::GetPayloadPoolDescriptor(uint32_t poolId) const noexcept
{
    PayloadPoolDescriptor descriptor{};
    const auto* meta = GetPayloadPoolState(poolId);
    if (!meta) {
        return descriptor;
    }
    descriptor.descriptorId = meta->payloadDescriptorId;
    descriptor.poolId = meta->poolId;
    descriptor.payloadMemoryDomain = meta->payloadMemoryDomain;
    descriptor.sharingMethod = meta->sharingMethod;
    descriptor.deviceId = meta->deviceId;
    descriptor.chunkCount = meta->chunkCount;
    descriptor.alignment = meta->alignment;
    descriptor.payloadStrideBytes = meta->payloadStrideBytes;
    descriptor.payloadCapacity = meta->payloadCapacity;
    descriptor.poolSizeBytes = meta->payloadPoolSizeBytes;
    return descriptor;
}

uint32_t MemoryManager::GetNumberOfMemPools() const noexcept
{
    return State() ? State()->mepoo.nPools : 0U;
}

PayloadPoolStatus MemoryManager::GetPayloadPoolStatus(uint32_t poolId) const noexcept
{
    const auto* pool = GetMemPool(poolId);
    const auto* meta = pool ? pool->State() : nullptr;
    if (!meta) {
        return {};
    }
    if (KernelManaged()) {
        try {
            kernel::Control observer;
            DbEndpoint endpoint{DB_ABI, meta->kernelPoolId, 0, 0, 0, 0};
            observer.Call(DB_OPEN_OBSERVER, &endpoint);
            const auto status = observer.Status();
            return {
                status.total - status.free, status.minFree,      status.total,  meta->chunkSize, meta->payloadCapacity,
                meta->payloadMemoryDomain,  meta->sharingMethod, meta->deviceId};
        } catch (...) {
            return {};
        }
    }
    return PayloadPoolStatus{
        meta->usedChunks.load(std::memory_order_relaxed),
        meta->minFree.load(std::memory_order_relaxed),
        meta->chunkCount,
        meta->chunkSize,
        meta->payloadCapacity,
        meta->payloadMemoryDomain,
        meta->sharingMethod,
        meta->deviceId,
    };
}

void MemoryManager::CopyString(char* destination, uint32_t capacity, const std::string& source) noexcept
{
    if (capacity == 0U) {
        return;
    }
    std::memset(destination, 0, capacity);
    std::strncpy(destination, source.c_str(), capacity - 1U);
}

uint64_t MemoryManager::NowNs() noexcept
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

} // namespace dma_broker
