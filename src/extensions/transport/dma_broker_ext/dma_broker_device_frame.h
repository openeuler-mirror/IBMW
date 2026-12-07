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

// Device-frame receive API of the dma_broker transport.
//
// A device frame is a broker chunk whose payload may live outside CPU memory
// (e.g. NPU HBM filled by the FPGA QDMA engine). The CPU never dereferences
// the address; it is handed to a device runtime (ACL/CANN aclrtMemcpy D2D,
// an NPU kernel input, ...). The receiver holds the chunk through a move-only
// DeviceFrameLease until the device work that reads it has completed.
//
// This mirrors rmw_dma_cpp's device-frame take/release API, expressed with
// IBMW subscription semantics (bounded outstanding leases, idempotent
// release from any thread, release still valid after the driver is gone).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#ifndef IBMW_DMA_BROKER_EXPORT
#define IBMW_DMA_BROKER_EXPORT __attribute__((visibility("default")))
#endif

namespace ibmw::extensions::dma_broker_extension {

enum class DeviceMemoryDomain : uint32_t {
    CPU_SHM = 0, // POSIX shared memory, CPU addressable
    NPU_HBM = 1, // NPU high-bandwidth memory, device address only
};

const char* DeviceMemoryDomainName(DeviceMemoryDomain domain) noexcept;

// Read-only description of one received frame (or one field of it).
struct DeviceFrameView {
    // Address of the selected field: payload base + fieldOffset. For NPU_HBM
    // this is a device address and MUST NOT be dereferenced by the CPU.
    const void* address = nullptr;
    size_t bytes = 0;
    DeviceMemoryDomain memoryDomain = DeviceMemoryDomain::CPU_SHM;
    uint32_t deviceId = 0;

    // Producer sequence and broker timestamps (CLOCK_TAI/monotonic ns as
    // provided by dma_broker; 0 when unavailable).
    uint64_t sequence = 0;
    uint64_t publishTaiNs = 0;
    uint64_t queuePushNs = 0;
    uint64_t waitsetNotifyNs = 0;
    // Local CLOCK_MONOTONIC ns around the broker take.
    uint64_t takeBeginNs = 0;
    uint64_t takeEndNs = 0;

    uint32_t chunkId = 0;
    uint64_t chunkGeneration = 0;
    // Full payload size of the chunk (fieldOffset + bytes <= payloadSize).
    uint32_t payloadSize = 0;
};

namespace internal {
class DeviceFrameLeaseState;
} // namespace internal

// Move-only ownership of one broker chunk. Destruction releases the chunk.
class IBMW_DMA_BROKER_EXPORT DeviceFrameLease {
public:
    DeviceFrameLease() noexcept = default;
    ~DeviceFrameLease();

    DeviceFrameLease(DeviceFrameLease&& other) noexcept;
    DeviceFrameLease& operator=(DeviceFrameLease&& other) noexcept;
    DeviceFrameLease(const DeviceFrameLease&) = delete;
    DeviceFrameLease& operator=(const DeviceFrameLease&) = delete;

    bool Valid() const noexcept { return static_cast<bool>(state_); }
    explicit operator bool() const noexcept { return Valid(); }

    const DeviceFrameView& View() const noexcept;

    // Returns the chunk to the broker. Idempotent and callable from any thread
    // (not concurrently on the same lease object). Still valid after the
    // driver is destroyed: endpoints with live leases are kept alive.
    void Release() noexcept;

    // Detaches the chunk from this lease WITHOUT returning it to the broker.
    // Use only when device work that reads the chunk may still be in flight
    // and cannot be fenced (e.g. an unknown async-copy completion). The lease
    // slot (maxOutstanding) is freed, but the chunk keeps occupying one of the
    // subscriber's broker held slots, so new frames are dropped once
    // retained + outstanding reach brokerMaxHeld - 1. The driver then never
    // unregisters the subscriber; the broker reclaims the chunk when this
    // process exits (kernel backend: quarantined until device work drains).
    void Retain() noexcept;

private:
    friend class DmaBrokerTransportDriver;
    explicit DeviceFrameLease(std::shared_ptr<internal::DeviceFrameLeaseState> state) noexcept
        : state_(std::move(state))
    {}

    std::shared_ptr<internal::DeviceFrameLeaseState> state_;
};

struct DeviceFrameOptions {
    // Field window inside the chunk payload. fieldBytes == 0 selects the whole
    // payload starting at fieldOffset.
    size_t fieldOffset = 0;
    size_t fieldBytes = 0;

    // Upper bound of leases held by the application at once. Frames arriving
    // while the bound is reached are dropped (counted), like retained loans.
    size_t maxOutstanding = 2;

    // Startup contract: the topic's pool must be in this domain, otherwise the
    // attach fails (no silent fallback). ANY accepts either.
    enum class Domain : uint8_t { ANY, CPU_SHM, NPU_HBM };
    Domain requiredDomain = Domain::NPU_HBM;

    // Optional device id contract; UINT32_MAX accepts any device.
    uint32_t requiredDeviceId = UINT32_MAX;
};

using DeviceFrameCallback = std::function<void(DeviceFrameLease&&)>;

} // namespace ibmw::extensions::dma_broker_extension
