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

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

// IBMW_R1_EXEMPT_BEGIN
#include "dds_ext/dds_transport_driver.h"
// IBMW_R1_EXEMPT_END

namespace ibmw::samples::transport_benchmark::dds_send_shm {

namespace {
// Distinct from dds_loaned's "dds_bench_loaned_topic" so the two
// samples can run side-by-side on the same host without their RTPS
// discovery / topic registries colliding (publisher.yaml also bumps
// domain_id 42 -> 43 to belt-and-braces this). Each non-Plain bench
// type still gets its own (topic, msg_type) entry so subscribers can
// route by type.
constexpr std::string_view kTopic = "dds_bench_send_shm_topic";

// Pull the dds_send_shm-specific bank helpers into the module namespace so
// the fan-out lambdas stay readable without explicit
// qualification.
using dds_send_bank::DispatchSendByPayloadBytes;
using dds_send_bank::FillBenchSendPayload;
using dds_send_bank::ForEachBenchSendType;
using dds_send_bank::SendPayloadSizeLabel;

// DDS topic of the DataWriter registered for SendT on kTopic. Mirrors
// DdsTransportDriver::GetDdsTopicName() in native mode (every dds_send_shm
// config uses ros2_compatible: false):
//   kTopic + "_native_" + msg_type with ':' and '.' replaced by '_'.
// IBMW_R2_EXEMPT_BEGIN: dds-only sample, topic name needed for the match wait
template <typename SendT>
std::string NativeDdsTopicName()
{
    std::string encoded = "dds:" + ibmw::dds::DdsTypeName<SendT>::get();
    std::replace(encoded.begin(), encoded.end(), ':', '_');
    std::replace(encoded.begin(), encoded.end(), '.', '_');
    return std::string(kTopic) + "_native_" + encoded;
}
// IBMW_R2_EXEMPT_END

bool IsPublisherProfileEnabled() noexcept
{
    const char* value = std::getenv("IBMW_DDS_SEND_SHM_PUBLISHER_PROFILE");
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Sleeps until the next tick. Behind schedule, drops the catch-up to avoid
// burst artifacts skewing the subscriber's percentile tail.
void WaitForNextTick(std::chrono::steady_clock::time_point& nextTick, std::chrono::nanoseconds periodNs)
{
    nextTick += periodNs;
    auto now = std::chrono::steady_clock::now();
    if (nextTick > now) {
        std::this_thread::sleep_until(nextTick);
    } else {
        nextTick = now;
    }
}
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
           "duration_sec={} message_count={} start_delay_ms={} warmup={}",
           opts_.label, opts_.payload_bytes, SendPayloadSizeLabel(opts_.payload_bytes), opts_.hz, opts_.duration_sec,
           opts_.message_count, opts_.start_delay_ms, opts_.warmup_messages);
    return true;
}

bool PublisherModule::Run()
{
    // No driver-bound resources -- dds_send_shm only uses standard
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

bool PublisherModule::WaitForSelectedPublisherMatch()
{
    using clock = std::chrono::steady_clock;
    constexpr auto kWriterMatchTimeout = std::chrono::seconds(10);
    constexpr auto kWriterMatchPoll = std::chrono::milliseconds(50);

    std::string ddsTopic;
    bool known = DispatchSendByPayloadBytes(opts_.payload_bytes, [&ddsTopic](auto typeTag) {
        ddsTopic = NativeDdsTopicName<typename decltype(typeTag)::type>();
    });
    if (!known) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: unsupported payload_bytes={} during match wait", opts_.payload_bytes);
        return false;
    }

    const auto deadline = clock::now() + kWriterMatchTimeout;
    int matchedCount = -1;
    while (running_ && clock::now() <= deadline) {
        matchedCount = driver_->GetPublicationMatchedCount(ddsTopic);
        if (matchedCount > 0) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
                   "PublisherModule: {} matched subscriber current_count={}", ddsTopic, matchedCount);
            return true;
        }
        std::this_thread::sleep_for(kWriterMatchPoll);
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
           "PublisherModule: {} failed to match a subscriber before publish "
           "timeout_ms={} current_count={}",
           ddsTopic, std::chrono::duration_cast<std::chrono::milliseconds>(kWriterMatchTimeout).count(), matchedCount);
    return false;
}

// Fixed-count runs stop after message_count messages, others at the deadline.
bool PublisherModule::ShouldContinue(uint32_t seq, std::chrono::steady_clock::time_point deadline) const
{
    if (!running_) {
        return false;
    }
    if (opts_.message_count > 0) {
        return seq < opts_.message_count;
    }
    return std::chrono::steady_clock::now() < deadline;
}

template <typename SendT>
void PublisherModule::SendOne(uint32_t seq, bool profileEnabled, PhaseProfile& fillProfile, PhaseProfile& sendProfile)
{
    // Heap-allocate the message: 4 MB on the stack would blow past
    // the default 8 MB pthread stack on the publisher thread.
    auto msg = std::make_unique<SendT>();
    const uint64_t fillStartNs = profileEnabled ? ibmw::common::util::MonotonicNs() : 0;
    FillBenchSendPayload(*msg, seq);
    if (profileEnabled) {
        fillProfile.Add(ibmw::common::util::MonotonicNs() - fillStartNs);
    }
    // Standard send path: engine CDR-serializes into a heap
    // BufferArray, then the dds driver hands the buffer to FastDDS
    // via GenericDdsPubSubType<T>::serialize. Wire format (CDR)
    // matches dds_loaned exactly so subscribers are byte-
    // interchangeable.
    const uint64_t sendStartNs = profileEnabled ? ibmw::common::util::MonotonicNs() : 0;
    ibmw::transport::Send(std::get<SenderSlot<SendT>>(senders_).sender, *msg);
    if (profileEnabled) {
        sendProfile.Add(ibmw::common::util::MonotonicNs() - sendStartNs);
    }
}

void PublisherModule::PublishLoop()
{
    using clock = std::chrono::steady_clock;

    const auto periodNs =
        std::chrono::nanoseconds(static_cast<int64_t>(1'000'000'000ULL / std::max<uint32_t>(opts_.hz, 1)));
    if (driver_ != nullptr && !WaitForSelectedPublisherMatch()) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: aborting publish loop because the selected DDS "
               "writer did not match a subscriber");
        return;
    }
    const auto deadline = clock::now() + std::chrono::seconds(opts_.duration_sec);

    uint32_t seq = 0;
    const bool profileEnabled = IsPublisherProfileEnabled();
    PhaseProfile fillProfile;
    PhaseProfile sendProfile;
    // Optional extra delay after the match (still inside the duration window,
    // as before) for configs that want the subscriber side to settle further.
    if (opts_.start_delay_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(opts_.start_delay_ms));
    }
    auto nextTick = clock::now();

    while (ShouldContinue(seq, deadline)) {
        // Static fan-out by payload_bytes -- mirrors dds_loaned so
        // any latency delta vs. that sample is attributable solely to the
        // publish-side path (CDR encode + transport copy here vs.
        // LoanedMessage zero-copy there).
        auto sendOne = [this, seq, profileEnabled, &fillProfile, &sendProfile](auto typeTag) {
            SendOne<typename decltype(typeTag)::type>(seq, profileEnabled, fillProfile, sendProfile);
        };
        if (!DispatchSendByPayloadBytes(opts_.payload_bytes, sendOne)) {
            // Caught by the Setup() validation; defensive only.
        }
        ++seq;

        WaitForNextTick(nextTick, periodNs);
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
           "PublisherModule done: total_seq={} mode={} target_count={} duration_sec={}", seq,
           opts_.message_count > 0 ? "fixed_count" : "duration", opts_.message_count, opts_.duration_sec);
    if (profileEnabled) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
               "PublisherModule publish profile: fill_count={} fill_avg_ns={} "
               "fill_max_ns={} send_count={} send_avg_ns={} send_max_ns={}",
               fillProfile.count, fillProfile.count == 0 ? 0 : fillProfile.total_ns / fillProfile.count,
               fillProfile.max_ns, sendProfile.count,
               sendProfile.count == 0 ? 0 : sendProfile.total_ns / sendProfile.count, sendProfile.max_ns);
    }
}

} // namespace ibmw::samples::transport_benchmark::dds_send_shm
