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

#pragma once

// IBMW transport driver over the FPGA team's dma_broker (the broker used by
// rmw_dma_cpp). It is the IBMW counterpart of rmw_dma_cpp: ROS 2 nodes on
// rmw_dma_cpp and IBMW modules on this driver meet on the same broker topics
// and the same CPU-DDR / NPU-HBM payload pools.
//
// Receive paths
//   OnMessage                 typed messages (ibmw framing or raw + configured
//                             serialization type), CPU pools only.
//   AttachLoaned              zero-copy POD view, chunk released after the
//                             callback (or when the user releases), CPU only.
//   AttachLoanedRetained      zero-copy POD lease with bounded outstanding
//                             count, CPU only (RetainedLoanCapabilityV1).
//   AttachDeviceFrames        device address of an HBM (or CPU) chunk field
//                             for NPU consumers; extension API.
// Publish paths (CPU pools only, as in rmw_dma_cpp)
//   Send / LoanSerializedSample   ibmw framing + serialized payload
//   LoanSample(kPodOnly)          raw POD bytes, interoperable with
//                                 rmw_dma_cpp loaned fixed-layout messages
//   LoanSample(kCtxMetaThenPayload) ibmw framing + raw payload
//
// Every capability mismatch (memory domain, payload size, type, pool) fails
// at registration time. Nothing silently falls back to a copy or to another
// driver; copy fallback must be enabled per topic and is counted.

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dma_broker_ext/dma_broker_device_frame.h"
#include "engine/transport/transport_driver.h"
#include "engine/transport/transport_driver_capabilities.h"

namespace ibmw::extensions::dma_broker_extension {

class IBMW_DMA_BROKER_EXPORT DmaBrokerTransportDriver
    : public runtime::core::transport::TransportDriver,
      public runtime::core::transport::TransportShutdownCapabilityV1,
      public runtime::core::transport::LoanedPodRegistrationCapabilityV1,
      public runtime::core::transport::RetainedLoanCapabilityV1 {
public:
    enum class MemoryDomainRequirement : uint8_t { ANY, CPU_SHM, NPU_HBM };
    enum class Framing : uint8_t {
        AUTO, // typed paths use IBMW, POD paths use RAW; no mixing per topic
        IBMW, // ibmw header (serialization type + ctx meta) + payload
        RAW,  // payload bytes only (rmw_dma_cpp fixed-layout interop)
    };

    struct TopicOptions {
        std::string topic;       // IBMW topic name (exact match)
        std::string brokerTopic; // default: topic without leading '/'
        std::string rosType;     // default: broker topic config, else msg_type
        MemoryDomainRequirement memoryDomain = MemoryDomainRequirement::ANY;
        Framing framing = Framing::AUTO;
        uint64_t payloadSize = 0;   // exact POD size contract; 0 = unchecked
        uint64_t queueCapacity = 0; // 0 = driver default
        bool allowCopyFallback = false;
        std::string serializationType; // typed receive on RAW topics
    };

    struct Options {
        std::string socketPath;  // default: $DMA_BROKER_SOCKET_PATH or broker default
        std::string runtimeName; // default: ibmw_<pid>
        std::string nodeName;    // default: runtime_name
        std::string nodeNamespace = "/";
        uint32_t domainId = 0;
        uint64_t queueCapacity = 16;
        uint32_t brokerMaxHeld = 8; // broker default_max_held_per_subscriber
        uint32_t waitTimeoutMs = 50;
        std::string dispatchThreadName = "ibmw_dmabroker";
        std::vector<uint32_t> dispatchThreadBindCpu;
        std::string dispatchThreadSchedPolicy;
        std::vector<TopicOptions> topics;
    };

    // Per-endpoint counters. A healthy zero-copy deployment shows
    // copied == 0 and drop counters are zero (except dropOutstandingLimit under load).
    struct EndpointStats {
        std::string topic;
        std::string brokerTopic;
        std::string kind; // typed | loaned | retained | device_frame
        std::string memoryDomain;
        uint64_t delivered = 0;
        uint64_t zeroCopy = 0;
        uint64_t copied = 0;
        uint64_t dropOutstandingLimit = 0;
        uint64_t dropNonContiguous = 0;
        uint64_t dropInvalid = 0;   // size/domain/device/framing mismatch
        uint64_t takeHeldLimit = 0; // broker TOO_MANY_CHUNKS_HELD
        uint64_t takeErrors = 0;
        uint64_t released = 0;
        uint64_t retained = 0;     // DeviceFrameLease::Retain() calls
        uint64_t retainedHeld = 0; // retained chunks still held by the broker
        uint64_t outstanding = 0;
        uint64_t maxOutstandingSeen = 0;
    };

    struct PublisherStats {
        std::string topic;
        std::string brokerTopic;
        uint64_t published = 0;
        uint64_t loanFailures = 0;
        uint64_t publishFailures = 0;
        uint64_t cancelled = 0;
    };

public:
    DmaBrokerTransportDriver();
    ~DmaBrokerTransportDriver() override;

    std::string_view Name() const noexcept override { return "dma_broker"; }
    IBMW_DECLARE_DRIVER_SLOT("dma_broker")

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;
    bool TryPrepareShutdown(std::chrono::milliseconds timeout) noexcept override;
    bool CanShutdownFromCurrentThread() const noexcept override;

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const noexcept override;

    void SetTransportCatalog(const runtime::core::transport::TransportCatalog* transportCatalogPtr) noexcept override;

    bool RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept override;
    bool RegisterLoanedPodTopic(const runtime::core::transport::TransportInfo& info, size_t initialSizeHint,
                                size_t alignment) noexcept override;
    bool OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept override;
    bool AttachLoaned(const runtime::core::transport::LoanedMessageHandlerWrapper& messageHandler) noexcept override;
    std::unique_ptr<runtime::core::transport::LoanedSubscriptionHandle> AttachLoanedRetained(
        const runtime::core::transport::LoanedMessageHandlerWrapper& messageHandler,
        runtime::core::transport::RetainedLoanOptions options) noexcept override;

    void Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept override;
    bool LoanSample(const runtime::core::transport::TransportInfo& info, size_t requestedSize,
                    runtime::core::transport::LoanMode mode, const ibmw::transport::Context* ctx,
                    runtime::core::transport::LoanedSampleHandle& outHandle) noexcept override;
    bool LoanSerializedSample(const runtime::core::transport::TransportInfo& info, const ibmw::transport::Context& ctx,
                              const void* msgPtr,
                              runtime::core::transport::LoanedSampleHandle& outHandle) noexcept override;
    void PublishLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept override;
    void ReleaseLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept override;

    // ----- Extension API -----

    // Subscribes to device frames of `topic`. Only valid between Initialize and
    // Start. Fails (nullptr) when the broker pool violates `options`. The
    // callback runs on the dispatch thread; the lease may be moved elsewhere
    // and released from any thread.
    std::unique_ptr<runtime::core::transport::LoanedSubscriptionHandle> AttachDeviceFrames(
        std::string_view topic, std::string_view msgType, const DeviceFrameOptions& options,
        DeviceFrameCallback callback) noexcept;

    // Most recently initialized driver in this process (nullptr if none). Lets
    // modules reach AttachDeviceFrames when the driver was registered by
    // DmaBrokerExtension. Valid until that driver is destroyed.
    static DmaBrokerTransportDriver* Active() noexcept;

    std::vector<EndpointStats> GetEndpointStats() const;
    std::vector<PublisherStats> GetPublisherStats() const;
    const Options& GetOptions() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ibmw::extensions::dma_broker_extension
