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

#include "publisher_module/publisher_module.h"

#include <chrono>
#include <memory>

namespace ibmw::samples::transport_benchmark::dds_send_tcp {

namespace {
// Distinct from dds_loaned's "dds_bench_loaned_topic" so the two
// samples can run side-by-side on the same host without their RTPS
// discovery / topic registries colliding (publisher.yaml also bumps
// domain_id 42 -> 43 to belt-and-braces this). Each non-Plain bench
// type still gets its own (topic, msg_type) entry so subscribers can
// route by type.
constexpr std::string_view kTopic = "dds_bench_send_tcp_topic";

// Pull the dds_send_tcp-specific bank helpers into the module namespace so
// the fan-out lambdas stay readable without explicit
// qualification.
using dds_send_bank::DispatchSendByPayloadBytes;
using dds_send_bank::FillBenchSendPayload;
using dds_send_bank::ForEachBenchSendType;
using dds_send_bank::SendPayloadSizeLabel;
} // namespace

bool PublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    auto cfgPath = core_.GetConfigurator().GetConfigFilePath();
    opts_ = LoadBenchOptions(cfgPath);
    if (SendPayloadSizeLabel(opts_.payload_bytes) == nullptr) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: payload_bytes={} not in supported bench "
               "matrix (1024/4096/16384/65536/262144/1048576/4194304)",
               opts_.payload_bytes);
        return false;
    }

    // Claim ALL 5 typed (topic, msg_type) slots in Setup() -- the
    // transport bus rejects new GetPublisher/RegisterSendType calls
    // "after start", and we cannot prove at Setup time which one a
    // future yaml will pick. Idle publisher URLs cost essentially
    // nothing on the dds side beyond a registry entry. The shared
    // GetPublisher(kTopic) returns the same SenderRef each call (the
    // transport bus de-dups on topic name); each typed RegisterSendType
    // adds its own DDS DataWriter keyed on (topic, msg_type).
    bool registered = ForEachBenchSendType([this](auto typeTag) {
        using SendT = typename decltype(typeTag)::type;
        auto& sender = std::get<SenderSlot<SendT>>(senders_).sender;
        sender = core_.GetTransport().GetPublisher(std::string(kTopic));
        if (!ibmw::transport::RegisterSendType<SendT>(sender)) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: RegisterSendType<{}> failed", SendPayloadSizeLabel(SendT::kPayloadBytes));
            return false;
        }
        return true;
    });
    if (!registered) {
        return false;
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
           "PublisherModule Setup OK: label={} payload_bytes={} ({}) hz={} "
           "duration_sec={} warmup={}",
           opts_.label, opts_.payload_bytes, SendPayloadSizeLabel(opts_.payload_bytes), opts_.hz, opts_.duration_sec,
           opts_.warmup_messages);
    return true;
}

bool PublisherModule::Run()
{
    // No driver-bound resources -- dds_send_tcp only uses standard
    // ibmw::transport::Send, which routes through the engine's bus and
    // hands off to the dds driver via the same MessageHandler path
    // as any other transport. Publisher thread can spin up immediately.
    running_ = true;
    thread_ = std::thread([this]() { PublishLoop(); });
    return true;
}

void PublisherModule::Stop()
{
    running_ = false;
    if (thread_.joinable()) {
        thread_.join();
    }
}

void PublisherModule::PublishLoop()
{
    using clock = std::chrono::steady_clock;

    const auto periodNs =
        std::chrono::nanoseconds(static_cast<int64_t>(1'000'000'000ULL / std::max<uint32_t>(opts_.hz, 1)));
    const auto deadline = clock::now() + std::chrono::seconds(opts_.duration_sec);

    uint32_t seq = 0;
    auto nextTick = clock::now();

    while (running_ && clock::now() < deadline) {
        // Static fan-out by payload_bytes -- mirrors dds_loaned so
        // any latency delta vs. that sample is attributable solely to the
        // publish-side path (CDR encode + transport copy here vs.
        // LoanedMessage zero-copy there).
        auto sendOne = [this, seq](auto typeTag) {
            using SendT = typename decltype(typeTag)::type;
            // Heap-allocate the message: 4 MB on the stack would blow past
            // the default 8 MB pthread stack on the publisher thread.
            auto msg = std::make_unique<SendT>();
            FillBenchSendPayload(*msg, seq);
            // Standard send path: engine CDR-serializes into a heap
            // BufferArray, then the dds driver hands the buffer to FastDDS
            // via GenericDdsPubSubType<T>::serialize. Wire format (CDR)
            // matches dds_loaned exactly so subscribers are byte-
            // interchangeable.
            ibmw::transport::Send(std::get<SenderSlot<SendT>>(senders_).sender, *msg);
        };
        if (!DispatchSendByPayloadBytes(opts_.payload_bytes, sendOne)) {
            // Caught by the Setup() validation; defensive only.
        }
        ++seq;

        nextTick += periodNs;
        auto now = clock::now();
        if (nextTick > now) {
            std::this_thread::sleep_until(nextTick);
        } else {
            // Behind schedule -- drop the catch-up to avoid burst artifacts
            // skewing the subscriber's percentile tail.
            nextTick = now;
        }
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo, "PublisherModule done: total_seq={}", seq);
}

} // namespace ibmw::samples::transport_benchmark::dds_send_tcp
