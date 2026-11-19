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
// the existing X-macro expansions stay readable without explicit
// qualification.
using dds_send_bank::FillBenchSendPayload;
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
#define IBMW_PUB_SETUP_REGISTER(LBL, N, ALIAS)                                  \
    {                                                                           \
        sender_##N##_ = core_.GetTransport().GetPublisher(std::string(kTopic)); \
        if (!ibmw::transport::RegisterSendType<ALIAS>(sender_##N##_)) {         \
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,       \
                   "PublisherModule: RegisterSendType<" LBL "> failed");        \
            return false;                                                       \
        }                                                                       \
    }
    IBMW_BENCH_SEND_FOR_EACH(IBMW_PUB_SETUP_REGISTER)
#undef IBMW_PUB_SETUP_REGISTER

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
#define IBMW_PUB_MATCH_TOPIC(LBL, N, ALIAS) \
    if (opts_.payload_bytes == (N))         \
        ddsTopic = NativeDdsTopicName<ALIAS>();
    IBMW_BENCH_SEND_FOR_EACH(IBMW_PUB_MATCH_TOPIC)
#undef IBMW_PUB_MATCH_TOPIC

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
    uint64_t fillCount = 0;
    uint64_t fillTotalNs = 0;
    uint64_t fillMaxNs = 0;
    uint64_t sendCount = 0;
    uint64_t sendTotalNs = 0;
    uint64_t sendMaxNs = 0;
    // Optional extra delay after the match (still inside the duration window,
    // as before) for configs that want the subscriber side to settle further.
    if (opts_.start_delay_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(opts_.start_delay_ms));
    }
    auto nextTick = clock::now();

    auto shouldContinue = [this, &seq, &deadline]() {
        if (!running_) {
            return false;
        }
        if (opts_.message_count > 0) {
            return seq < opts_.message_count;
        }
        return clock::now() < deadline;
    };

    while (shouldContinue()) {
        // Static fan-out by payload_bytes -- mirrors dds_loaned so
        // any latency delta vs. that sample is attributable solely to the
        // publish-side path (CDR encode + transport copy here vs.
        // LoanedMessage zero-copy there).
#define IBMW_PUB_LOOP_DISPATCH(LBL, N, ALIAS)                                                \
    if (opts_.payload_bytes == (N)) {                                                        \
        /* Heap-allocate the message: 4 MB on the stack would blow past   */                 \
        /* the default 8 MB pthread stack on the publisher thread.        */                 \
        auto msg = std::make_unique<ALIAS>();                                                \
        const uint64_t fillStartNs = profileEnabled ? ibmw::common::util::MonotonicNs() : 0; \
        FillBenchSendPayload(*msg, seq);                                                     \
        if (profileEnabled) {                                                                \
            const uint64_t fillNs = ibmw::common::util::MonotonicNs() - fillStartNs;         \
            ++fillCount;                                                                     \
            fillTotalNs += fillNs;                                                           \
            fillMaxNs = std::max(fillMaxNs, fillNs);                                         \
        }                                                                                    \
        /* Standard send path: engine CDR-serializes into a heap         */                  \
        /* BufferArray, then the dds driver hands the buffer to FastDDS  */                  \
        /* via GenericDdsPubSubType<T>::serialize. Wire format (CDR)     */                  \
        /* matches dds_loaned exactly so subscribers are byte-           */                  \
        /* interchangeable.                                              */                  \
        const uint64_t sendStartNs = profileEnabled ? ibmw::common::util::MonotonicNs() : 0; \
        ibmw::transport::Send(sender_##N##_, *msg);                                          \
        if (profileEnabled) {                                                                \
            const uint64_t sendNs = ibmw::common::util::MonotonicNs() - sendStartNs;         \
            ++sendCount;                                                                     \
            sendTotalNs += sendNs;                                                           \
            sendMaxNs = std::max(sendMaxNs, sendNs);                                         \
        }                                                                                    \
    } else
        IBMW_BENCH_SEND_FOR_EACH(IBMW_PUB_LOOP_DISPATCH)
        {
            // Caught by the Setup() validation; defensive only.
        }
#undef IBMW_PUB_LOOP_DISPATCH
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

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
           "PublisherModule done: total_seq={} mode={} target_count={} duration_sec={}", seq,
           opts_.message_count > 0 ? "fixed_count" : "duration", opts_.message_count, opts_.duration_sec);
    if (profileEnabled) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
               "PublisherModule publish profile: fill_count={} fill_avg_ns={} "
               "fill_max_ns={} send_count={} send_avg_ns={} send_max_ns={}",
               fillCount, fillCount == 0 ? 0 : fillTotalNs / fillCount, fillMaxNs, sendCount,
               sendCount == 0 ? 0 : sendTotalNs / sendCount, sendMaxNs);
    }
}

} // namespace ibmw::samples::transport_benchmark::dds_send_shm
