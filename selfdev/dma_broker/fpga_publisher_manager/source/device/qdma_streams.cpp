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

#include "dma_data_manager/qdma_streams.h"
#include <dma_broker/runtime/runtime.h>
#include <dma_broker/internal/memory/payload_pool_mapping_manager.h>
#include <dma_broker/internal/memory/payload_transfer_session.h>
#include <dma_broker/internal/mepoo/memory_manager.h>
#include <dma_broker/kernel/client.h>
#include <qdma_npu.h>
#include <iostream>
#include <algorithm>
#include <sstream>
#include <vector>

namespace dma_data_manager {
namespace {
void Require(bool ok, const std::string& reason)
{
    if (!ok) {
        throw std::runtime_error(reason);
    }
}
void Check(int code, const char* operation)
{
    Require(code == 0, std::string(operation) + ": " + std::to_string(code));
}
void InitializeNchw(dma_broker::PayloadPoolMappingManager& mappings, dma_broker::PayloadPoolMapping& mapping,
                    uint32_t kernelPool, uint32_t topic, uint32_t bytes)
{
    dma_broker::kernel::Control writer;
    DbEndpoint endpoint{DB_ABI, kernelPool, topic, 0, 0, 0};
    writer.Call(DB_OPEN_PUBLISHER, &endpoint);
    const auto count = mapping.Config().chunkCount;
    std::vector<DbToken> loans;
    try {
        // Reserve every chunk: initialization must never overwrite a held frame.
        for (uint32_t i = 0; i < count; ++i) {
            DbToken token{};
            writer.Call(DB_LOAN, &token);
            loans.push_back(token);
        }
        std::string error;
        const auto& config = mapping.Config();
        auto transfer = mappings.CreatePayloadTransferSession(config.payloadMemoryDomain, config.sharingMethod,
                                                              config.deviceId, error);
        Require(transfer && transfer->IsValid(), error);
        const std::vector<float> padding(bytes / sizeof(float), -1.0F);
        for (const auto& token : loans) {
            Require(transfer->Write(mapping.GetPayloadMemoryInfoByChunkId(token.chunkId), padding.data(), bytes, error),
                    error);
        }
        for (auto& token : loans) {
            writer.Call(DB_CANCEL, &token);
        }
        loans.clear();
    } catch (...) {
        for (auto& token : loans) {
            (void)::ioctl(writer.GetFd(), DB_CANCEL, &token);
        }
        throw;
    }
}
} // namespace
struct QdmaStreams::Impl {
    struct Stream {
        uint32_t publisher{}, kernelPool{}, qid{};
        bool authorized{false};
        qdma_pool* mapping{};
    };
    dma_broker::Runtime runtime;
    std::shared_ptr<dma_broker::PayloadPoolMappingManager> mappings;
    std::unique_ptr<dma_broker::MemoryManager> memory;
    uint32_t node{dma_broker::INVALID_NODE_ID};
    std::vector<Stream> streams;
    bool active{false};
    explicit Impl(const std::string& socket)
        : runtime(dma_broker::Runtime::InitRuntime("dma-data-manager", socket)),
          mappings(std::make_shared<dma_broker::PayloadPoolMappingManager>())
    {
        Require(bool(mappings), "payload mapping manager unavailable");
    }
    void RegisterManagerNode();
    dma_broker::PayloadPoolMapping& MapStreamPool(const dma_broker::RegistrationResult& publisher,
                                                  const StreamConfig& stream);
    void* AuthorizeAndBindStream(const StreamConfig& stream, const dma_broker::RegistrationResult& publisher,
                                 dma_broker::PayloadPoolMapping& mapping, Stream& endpoint);
    void ConfigureStreamFrame(const StreamConfig& stream, const Stream& endpoint);
    void BindStream(const StreamConfig& stream);
};

void QdmaStreams::Impl::RegisterManagerNode()
{
    dma_broker::NodeRegistrationRequest request{};
    dma_broker::AssignFixedString(request.nodeName, "dma_data_manager");
    dma_broker::AssignFixedString(request.nodeNamespace, "/dma_data_manager");
    auto registration = runtime.RegisterNode(request);
    Require(!registration.hasError, registration.error);
    node = registration.nodeId;
}

dma_broker::PayloadPoolMapping& QdmaStreams::Impl::MapStreamPool(const dma_broker::RegistrationResult& publisher,
                                                                 const StreamConfig& stream)
{
    Require((publisher.payloadMemoryDomain == dma_broker::PayloadMemoryDomain::CPU_SHM &&
             publisher.sharingMethod == dma_broker::PayloadMemorySharingMethod::POSIX_SHM) ||
                (publisher.payloadMemoryDomain == dma_broker::PayloadMemoryDomain::NPU_HBM &&
                 publisher.sharingMethod == dma_broker::PayloadMemorySharingMethod::CANN_IPC),
            "QDMA requires a registered CPU POSIX SHM or CANN HBM pool");
    std::string error;
    Require(mappings->EnsurePoolMapped(runtime, publisher, error), error);
    auto* mapping = mappings->GetPoolMapping(publisher.poolId);
    Require(mapping && mapping->IsReady(), "payload mapping unavailable");
    const auto& layout = mapping->Config();
    const bool nchw = stream.payloadLayout == "nchw_fp32";
    Require(layout.payloadCapacity == layout.payloadStrideBytes && layout.chunkCount >= 3 &&
                (nchw ? layout.payloadStrideBytes >= uint64_t(stream.statusOffset) + stream.packetStride
                      : layout.payloadStrideBytes == stream.packetCount * stream.packetStride),
            "pool chunk size does not fit the configured layout, or fewer than 3 chunks");
    return *mapping;
}

void* QdmaStreams::Impl::AuthorizeAndBindStream(const StreamConfig& stream,
                                                const dma_broker::RegistrationResult& publisher,
                                                dma_broker::PayloadPoolMapping& mapping, Stream& endpoint)
{
    const auto& layout = mapping.Config();
    const auto packets = stream.packetCount;
    const bool nchw = stream.payloadLayout == "nchw_fp32";
    qdma_npu_payload_layout dense{};
    if (nchw) {
        dense.version = QDMA_NPU_LAYOUT_ABI;
        dense.kind = QDMA_NPU_LAYOUT_NCHW_FP32;
        dense.chunk_bytes = static_cast<uint32_t>(layout.payloadStrideBytes);
        dense.chunk_count = layout.chunkCount;
        dense.payload_bytes = stream.width * stream.height * 3 * sizeof(float);
        dense.packet_count = packets;
        dense.status_offset = stream.statusOffset;
        dense.status_bytes = stream.packetLengths.back();
        std::copy(stream.packetOffsets.begin(), stream.packetOffsets.end(), dense.packet_offset);
        const auto* pool = memory->GetPayloadPoolState(publisher.poolId);
        Require(pool && pool->kernelPoolId, "kernel pool metadata missing");
        // Finish and return all initialization loans before device authorization.
        InitializeNchw(*mappings, mapping, pool->kernelPoolId, publisher.topicId, dense.payload_bytes);
    }
    std::string error;
    auto* address = mapping.GetPayloadMemoryInfoByChunkId(0).payloadAddress;
    Require(runtime.AuthorizeDevicePublisher(publisher.publisherId, reinterpret_cast<uintptr_t>(address),
                                             layout.poolSizeBytes, endpoint.kernelPool, error),
            error);
    endpoint.authorized = true;
    qdma_npu_config cfg{stream.queueId,
                        stream.packetStride,
                        stream.ringSizeIndex,
                        stream.bufferSizeIndex,
                        stream.completionRingSizeIndex,
                        ACL_MEM_MALLOC_HUGE_FIRST};
    if (nchw) {
        Check(qdma_pool_bind_layout(stream.device.c_str(), &cfg, endpoint.kernelPool, &dense, &endpoint.mapping),
              "QDMA bind NCHW Broker pool");
    } else {
        Check(qdma_pool_bind(stream.device.c_str(), &cfg, endpoint.kernelPool, &endpoint.mapping),
              "QDMA bind Owner-registered Broker pool");
    }
    return address;
}

void QdmaStreams::Impl::ConfigureStreamFrame(const StreamConfig& stream, const Stream& endpoint)
{
    qdma_npu_frame_config frame{};
    frame.packet_count = stream.packetCount;
    frame.flags = stream.frameMode == "completion"   ? QDMA_NPU_FRAME_COMPLETION
                  : stream.frameMode == "irq_notify" ? QDMA_NPU_FRAME_IRQ_NOTIFY
                                                     : QDMA_NPU_FRAME_IRQ_NOTIFY | QDMA_NPU_FRAME_LATEST;
    std::copy(stream.packetLengths.begin(), stream.packetLengths.end(), frame.packet_length);
    Check(qdma_pool_configure(endpoint.mapping, endpoint.kernelPool, &frame), "QDMA Broker record configure");
}

void QdmaStreams::Impl::BindStream(const StreamConfig& stream)
{
    const auto topicConfig = runtime.GetTopicConfig(stream.topic);
    Require(!topicConfig.hasError, topicConfig.error);
    dma_broker::PublisherRegistrationRequest request{};
    request.nodeId = node;
    request.service = dma_broker::MakeServiceDescription(topicConfig.rosType, stream.topic,
                                                         dma_broker::InterfaceSource::DMA_DATA_MANAGER);
    auto publisher = runtime.RegisterPublisher(request);
    Require(!publisher.hasError, publisher.error);
    streams.push_back({publisher.publisherId, 0, stream.queueId, false, nullptr});
    auto& endpoint = streams.back();
    if (!memory) {
        // Existing control metadata opens CPU mappings in our shared
        // mapping manager; it does not allocate another payload pool.
        memory = std::make_unique<dma_broker::MemoryManager>(publisher.shmName, mappings);
        Require(memory->IsValid(), memory->Error());
    }
    auto& mapping = MapStreamPool(publisher, stream);
    const auto* address = AuthorizeAndBindStream(stream, publisher, mapping, endpoint);
    ConfigureStreamFrame(stream, endpoint);
    std::cout << "STREAM_BOUND name=" << stream.name << " qid=" << stream.queueId << " topic=" << stream.topic
              << " pool=" << publisher.poolId << " ros_type=" << topicConfig.rosType
              << " memory_domain=" << static_cast<unsigned>(publisher.payloadMemoryDomain)
              << " frame_mode=" << stream.frameMode << " kernel_pool=" << endpoint.kernelPool << " local_va=" << address
              << std::endl;
}

QdmaStreams::QdmaStreams(const std::string& socket, const std::vector<StreamConfig>& streams)
    : impl(std::make_unique<Impl>(socket))
{
    try {
        impl->RegisterManagerNode();
        for (const auto& stream : streams) {
            impl->BindStream(stream);
        }
    } catch (...) {
        Close();
        throw;
    }
}
QdmaStreams::~QdmaStreams()
{
    // A failed STOP must not silently close a device import used by DMA.
    try {
        Close();
    } catch (...) {
        std::terminate();
    }
}
bool QdmaStreams::Running() const noexcept
{
    return impl->active;
}
void QdmaStreams::Start()
{
    Require(!impl->active && !impl->streams.empty(), "already running or no configured streams");
    impl->active = true;
    for (auto& stream : impl->streams) {
        Check(qdma_pool_start(stream.mapping), "QDMA start");
    }
}
void QdmaStreams::Stop()
{
    int failure = 0;
    for (auto& stream : impl->streams) {
        if (!stream.mapping) {
            continue;
        }
        const int result = qdma_pool_stop(stream.mapping);
        if (result) {
            failure = result;
        }
    }
    Check(failure, "QDMA stop (mapping retained)");
    impl->active = false;
}
void QdmaStreams::Close()
{
    Require(!impl->active, "QDMA active: confirm FPGA OFF and STOP before shutdown");
    std::string error;
    for (auto& stream : impl->streams) {
        if (stream.mapping) {
            Check(qdma_pool_unbind(&stream.mapping), "QDMA unbind Broker pool");
        }
        if (stream.authorized) {
            Require(impl->runtime.RevokeDevicePublisher(stream.publisher, error), error);
            stream.authorized = false;
        }
        if (stream.publisher) {
            Require(impl->runtime.UnregisterPublisher(stream.publisher, error), error);
            stream.publisher = 0;
        }
    }
    impl->mappings->UnmapAll();
    impl->memory.reset();
    if (impl->node != dma_broker::INVALID_NODE_ID) {
        Require(impl->runtime.UnregisterNode(impl->node, error), error);
        impl->node = dma_broker::INVALID_NODE_ID;
    }
}
std::string QdmaStreams::Status() const
{
    std::ostringstream out;
    out << "OK running=" << impl->active;
    for (const auto& stream : impl->streams) {
        dma_broker::kernel::Control observer;
        DbEndpoint endpoint{DB_ABI, stream.kernelPool, 0, 0, 0, 0};
        observer.Call(DB_OPEN_OBSERVER, &endpoint);
        const auto value = observer.Status();
        DbDeviceStatus device{};
        observer.Call(DB_DEVICE_STATUS, &device);
        DbDmaStatus dma{};
        observer.Call(DB_DMA_STATUS, &dma);
        out << " q" << stream.qid << "_free=" << value.free << " q" << stream.qid << "_loaned=" << value.loaned << " q"
            << stream.qid << "_refs=" << value.references << " q" << stream.qid << "_published=" << value.publications
            << " q" << stream.qid << "_quarantine=" << value.quarantined << " q" << stream.qid
            << "_authorized=" << device.authorized << " q" << stream.qid << "_attached=" << device.attached << " q"
            << stream.qid << "_registered=" << dma.registered << " q" << stream.qid << "_dma_users=" << dma.users
            << " q" << stream.qid << "_invalidated=" << dma.invalidated;
    }
    return out.str();
}
} // namespace dma_data_manager
