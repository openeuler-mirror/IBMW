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

// iox_send subscriber module: standard IBMW receive-side stack -- no
// extension-only API. Registers OnMessage<PlainT> for each Plain bench
// type in the bank; whichever one the publisher actually fires (per
// payload_bytes in publisher.yaml) feeds the same LatencyStats. On
// Stop(), the summary is logged and (if csv_path is set) appended to
// the shared CSV file.
// Design IDENTICAL to iox_loaned_ctx subscriber_module so that any
// latency delta between the two samples is attributable purely to the
// publish-side path (Send + memcpy here vs. ctx-meta loan there). The
// only structural difference is the absence of the iceoryx driver
// pointer -- iox_send never calls an extension-specific API.

#pragma once

#include <atomic>
#include <mutex>
#include <optional>

#include "cpp/module_base.h"
#include "cpp/transport/transport_factory.h"

#include "base/benchmark_util.h"
#include "bench_options.h"
#include "bench_plain_payloads.h"
#include "benchmark_run_state.h"

namespace ibmw::samples::transport_benchmark::iox_send {

class SubscriberModule : public ibmw::Module {
public:
    SubscriberModule() = default;
    ~SubscriberModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "IoxSendSubscriberModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    void RecordSample(uint64_t recvNs, uint64_t sendNs, uint32_t seq, bool payloadValid);

    ibmw::Runtime core_;
    BenchOptions opts_;

    // The DDS-style subscription executor delivers callbacks from the
    // engine thread pool. Single-active-type per run, but stats_mu_ is
    // cheap insurance against future fan-in (and against any debug build
    // that fires multiple typed handlers concurrently).
    std::mutex stats_mu_;
    ibmw::common::util::LatencyStats stats_;

    std::optional<SubscriberAccounting> accounting_;
    std::atomic<bool> finalized_{false};

    // Per-payload typed receivers (switched from raw
    // GetSubscriber+OnMessage<T> to the subscriber_for<T> facade).
    // ReceiverAccess<T> is move-only and not default-constructible, so
    // each slot is held in std::optional and emplaced in Setup().
    template <typename PlainT>
    using ReceiverSlot = std::optional<ibmw::transport::ReceiverAccess<PlainT>>;
    BenchPlainSlots<ReceiverSlot> subs_;
};

} // namespace ibmw::samples::transport_benchmark::iox_send
