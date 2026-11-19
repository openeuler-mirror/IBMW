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

// dds_send_shm publisher module: drives the standard non-loaned DDS Send
// path of the dds extension.
// On every tick it constructs a typed non-plain bench message (one of
// dds_send_bank::BenchSendPayload{1KB,16KB,256KB,1MB,4MB} per the
// `payload_bytes` yaml setting) and publishes it through the standard
// `ibmw::transport::Send(publisher, msg)` call.
// CRITICAL: dds_send_shm uses bench_send_payloads.h (a parallel non-Plain
// type bank) instead of bench_plain_payloads.h. The Plain bank opts
// types into PlainDdsPubSubType<T> via IBMW_DDS_PLAIN_TYPE which sets
// is_plain()==true and lets FastDDS engage DataSharing/SHM zero-copy.
// dds_send_shm wants the OPPOSITE -- the standard publish path (FastCDR
// serialise + transport buffer copy) so the matrix can isolate the
// DataSharing benefit. Sharing one type across both samples would
// silently re-engage DataSharing in dds_send_shm (global trait
// specialisation reaches every TU). See bench_send_payloads.h header
// comment for details.
// Inside the engine + dds driver, the standard Send path means:
//   1. the engine CDR-serializes the message into a heap-allocated
//      buffer (BufferArray + FlatBuffer allocator on the heap),
//   2. the dds driver hands the buffer to FastDDS via
//      GenericDdsPubSubType<T>::serialize (which copies into a
//      SerializedPayload_t -- and from there FastDDS routes it over
//      the SHM transport when both peers advertise SHM, UDP otherwise),
//   3. publishes.
// The transport (DDS, with SHM autoselected by FastDDS) and the wire
// format (CDR, identical to dds_loaned and the iox_* samples on the
// receiver side after deserialize) match dds_loaned. The only
// publish-path difference is the extra CDR encode + transport-side
// copy. Subtracting dds_send_shm latency from dds_loaned latency therefore
// isolates the publish-side LoanedMessage-vs-CDR+memcpy contribution.
// Static-fan-out design (apples-to-apples with dds_loaned):
//   The module registers all 5 typed publishers (one per Plain bench
//   type) in Setup(); PublishLoop dispatches per-tick to the publisher
//   matching opts_.payload_bytes via DispatchSendByPayloadBytes. The
//   same bank is shared across iox_loaned_ctx / iox_send / dds_loaned /
//   dds_send_shm / tcp_send so all rows compare a byte-identical message.
// Publishing itself needs no driver pointer. The standalone main injects
// the dds driver only so PublishLoop can wait (bounded) until the selected
// DataWriter has matched a subscriber instead of sleeping blindly; without
// a driver the loop starts immediately as before.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include "cpp/module_base.h"

#include "bench_options.h"
#include "bench_send_payloads.h"

// IBMW_R2_EXEMPT_BEGIN: driver only used for the bounded publication-match wait
namespace ibmw::extensions::dds_extension {
class DdsTransportDriver;
} // namespace ibmw::extensions::dds_extension
// IBMW_R2_EXEMPT_END

namespace ibmw::samples::transport_benchmark::dds_send_shm {

class PublisherModule : public ibmw::Module {
public:
    PublisherModule() = default;
    ~PublisherModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "DdsSendPublisherModule"};
    }

    // Optional: injected from the standalone main between
    // engine.Initialize() and engine.Start(); stable for the engine lifetime.
    // IBMW_R2_EXEMPT_BEGIN
    // IBMW_R3_EXEMPT_BEGIN
    void SetDdsDriver(ibmw::extensions::dds_extension::DdsTransportDriver* d) { driver_ = d; }
    // IBMW_R3_EXEMPT_END
    // IBMW_R2_EXEMPT_END

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    // Count, total and maximum duration of one profiled publish phase.
    struct PhaseProfile {
        uint64_t count = 0;
        uint64_t total_ns = 0;
        uint64_t max_ns = 0;

        void Add(uint64_t ns)
        {
            ++count;
            total_ns += ns;
            max_ns = std::max(max_ns, ns);
        }
    };

    void PublishLoop();
    bool ShouldContinue(uint32_t seq, std::chrono::steady_clock::time_point deadline) const;
    template <typename SendT>
    void SendOne(uint32_t seq, bool profileEnabled, PhaseProfile& fillProfile, PhaseProfile& sendProfile);
    bool WaitForSelectedPublisherMatch();

    ibmw::Runtime core_;
    // IBMW_R2_EXEMPT_BEGIN
    // IBMW_R3_EXEMPT_BEGIN
    ibmw::extensions::dds_extension::DdsTransportDriver* driver_{nullptr};
    // IBMW_R3_EXEMPT_END
    // IBMW_R2_EXEMPT_END

    // One SenderRef per non-plain bench type, following the dds_send_shm-specific
    // bank type list (BenchSendSlots) so the static fan-out stays in
    // lock-step with iox_loaned_ctx / dds_loaned / etc. even though the
    // underlying types differ (non-Plain vs Plain).
    template <typename SendT>
    struct SenderSlot {
        ibmw::transport::SenderRef sender;
    };
    dds_send_bank::BenchSendSlots<SenderSlot> senders_;

    BenchOptions opts_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace ibmw::samples::transport_benchmark::dds_send_shm
