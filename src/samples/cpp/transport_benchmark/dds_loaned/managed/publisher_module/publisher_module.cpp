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

// IBMW_R1_EXEMPT_BEGIN
#include "dds_types/util/dds_type_support.h"
// IBMW_R1_EXEMPT_END

namespace ibmw::samples::transport_benchmark::dds_loaned {

namespace {
// Single shared IBMW topic across all 5 typed publishers. Each Plain
// bench type still gets its OWN DDS topic at the FastDDS layer because
// DdsTransportDriver::GetDdsTopicName() encodes the type into the DDS
// topic suffix when ros2_compatible=false:
//   dds_topic = ibmw_topic + "_native_" + sanitize(msg_type)
// So our 5 typed slots map to 5 distinct FastDDS DataWriters under the
// same IBMW topic name -- exactly what we want.
constexpr std::string_view kTopic = "dds_bench_loaned_topic";

// Resolve the DDS topic name the dds driver uses internally when it
// registered our type via RegisterSendType<PlainT>. The driver keys
// every PublisherInfo on this exact string (see dds_transport_driver.cpp
// GetDdsTopicName / publisher_map_), so create_publisher() must look up
// the DataWriter by the same key. We can't go through
// create_publisher_with_driver_config() because that helper only
// rewrites the IBMW topic in ros2_compatible mode; in native mode it
// just passes ibmw_topic straight through, which would miss our
// "_native_<type>" registration.
// Mirrors the encoding rule in DdsTransportDriver::GetDdsTopicName(): every
// ':' and '.' in the type name becomes '_', and the result is appended to
// the IBMW topic after "_native_". The type name is the full msg_type
// (i.e. "dds:" + DdsTypeName<T>::get()).
inline std::string ResolveDdsTopicName(const std::string& msgType)
{
    std::string encoded = msgType;
    std::replace(encoded.begin(), encoded.end(), ':', '_');
    std::replace(encoded.begin(), encoded.end(), '.', '_');
    return std::string(kTopic) + "_native_" + encoded;
}

// The msg_type strings MUST match what GetDdsMessageTypeSupport<T>()
// stamps onto the type-support record (i.e. "dds:" + DdsTypeName<T>).
template <typename PlainT>
inline std::string MsgTypeOf()
{
    return std::string("dds:ibmw::samples::transport_benchmark::BenchPlainPayload") +
           PayloadSizeLabel(PlainT::kPayloadBytes);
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
    if (PayloadSizeLabel(opts_.payload_bytes) == nullptr) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: payload_bytes={} not in supported bench "
               "matrix (1024/4096/16384/65536/262144/1048576/4194304)",
               opts_.payload_bytes);
        return false;
    }

    // Engine-side wiring MUST happen in Setup() -- the dds driver is in
    // State::kInit only between Initialize() and Start(); RegisterSendType
    // refuses to add new (topic, type) entries once the engine has
    // started. Each RegisterSendType<PlainT> below also triggers
    // type.register_type() against the FastDDS Participant and creates
    // the underlying DataWriter, so by Run() time GetDataWriter() is
    // guaranteed to return non-null for all 5 types.
    // The shared GetPublisher(kTopic) call returns the same SenderRef
    // each time (transport bus de-dups on topic name); each typed
    // RegisterSendType adds its own DDS topic keyed on
    // ResolveDdsTopicName(msg_type).
    bool registered = ForEachBenchPlainType([this](auto typeTag) {
        using PlainT = typename decltype(typeTag)::type;
        auto& slot = std::get<TypedSlot<PlainT>>(slots_);
        slot.sender = core_.GetTransport().GetPublisher(std::string(kTopic));
        if (!ibmw::transport::RegisterSendType<PlainT>(slot.sender)) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: RegisterSendType<{}> failed", PayloadSizeLabel(PlainT::kPayloadBytes));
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
           opts_.label, opts_.payload_bytes, PayloadSizeLabel(opts_.payload_bytes), opts_.hz, opts_.duration_sec,
           opts_.warmup_messages);
    return true;
}

bool PublisherModule::Run()
{
    if (driver_ == nullptr) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: dds driver not injected before Run()");
        return false;
    }

    // Build all 5 typed Ros2StylePublishers around the FastDDS
    // DataWriters that the driver created in Setup(). We bypass
    // create_publisher_with_driver_config<T>() and call the lower-level
    // create_publisher<T>() directly because the driver-config helper
    // only rewrites IBMW topic -> DDS topic in ros2_compatible mode; in
    // our native mode it passes ibmw_topic straight through, which would
    // miss the "_native_<type>" suffix the driver actually registered.
    // From this point on, the chosen slot's publish path is:
    //   borrow_loaned_message() -> write Plain fields directly into the
    //   loaned SHM chunk -> publish(std::move(loaned)). No engine CDR,
    //   no heap copy.
    bool created = ForEachBenchPlainType([this](auto typeTag) {
        using PlainT = typename decltype(typeTag)::type;
        const char* label = PayloadSizeLabel(PlainT::kPayloadBytes);
        auto& slot = std::get<TypedSlot<PlainT>>(slots_);
        const std::string ddsTopic = ResolveDdsTopicName(MsgTypeOf<PlainT>());
        slot.typed_pub = ibmw::extensions::dds_extension::create_publisher<PlainT>(driver_, ddsTopic);
        if (slot.typed_pub == nullptr) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: create_publisher<{}> failed for dds_topic={}", label, ddsTopic);
            return false;
        }
        // Surface plain-ness + loan capability up-front so a missing
        // DataSharing wiring (yaml typo, no compatible reader, etc.) is
        // visible in the log instead of silently degrading to fallback.
        bool canLoan = slot.typed_pub->can_loan_messages();
        bool isPlain = driver_->IsPlainType(ddsTopic);
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
               "PublisherModule: slot {} ready dds_topic={} is_plain={} can_loan={}", label, ddsTopic, isPlain,
               canLoan);
        if (!isPlain || !canLoan) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: slot {} not zero-copy capable -- "
                   "publish would silently fall back to copy path",
                   label);
            return false;
        }
        return true;
    });
    if (!created) {
        return false;
    }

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
    std::apply([](auto&... slot) { (slot.typed_pub.reset(), ...); }, slots_);
}

bool PublisherModule::WaitForSelectedPublisherMatch()
{
    using clock = std::chrono::steady_clock;
    constexpr auto kWriterMatchTimeout = std::chrono::seconds(10);
    constexpr auto kWriterMatchPoll = std::chrono::milliseconds(50);

    if (driver_ == nullptr) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: DDS driver is null before match wait");
        return false;
    }

    auto waitForSlot = [this, &kWriterMatchTimeout, &kWriterMatchPoll](auto& slot, const char* label) -> bool {
        if (!slot.typed_pub) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: slot {} has no typed publisher before match wait", label);
            return false;
        }

        const auto deadline = clock::now() + kWriterMatchTimeout;
        int matchedCount = 0;
        while (running_ && clock::now() <= deadline) {
            matchedCount = driver_->GetPublicationMatchedCount(slot.typed_pub->get_topic_name());
            if (matchedCount > 0) {
                MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
                       "PublisherModule: slot {} matched subscriber current_count={}", label, matchedCount);
                return true;
            }
            std::this_thread::sleep_for(kWriterMatchPoll);
        }

        matchedCount = driver_->GetPublicationMatchedCount(slot.typed_pub->get_topic_name());
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: slot {} failed to match subscriber before publish "
               "timeout_ms={} current_count={}",
               label, std::chrono::duration_cast<std::chrono::milliseconds>(kWriterMatchTimeout).count(), matchedCount);
        return false;
    };

    bool matched = false;
    bool dispatched = DispatchByPayloadBytes(opts_.payload_bytes, [this, &waitForSlot, &matched](auto typeTag) {
        using PlainT = typename decltype(typeTag)::type;
        matched = waitForSlot(std::get<TypedSlot<PlainT>>(slots_), PayloadSizeLabel(PlainT::kPayloadBytes));
    });
    if (!dispatched) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: unsupported payload_bytes={} during match wait", opts_.payload_bytes);
        return false;
    }
    return matched;
}

void PublisherModule::PublishLoop()
{
    using clock = std::chrono::steady_clock;

    const auto periodNs =
        std::chrono::nanoseconds(static_cast<int64_t>(1'000'000'000ULL / std::max<uint32_t>(opts_.hz, 1)));

    uint32_t seq = 0;
    uint64_t loanFailed = 0;
    uint64_t publishFailed = 0;
    uint64_t fallbackCount = 0;

    if (!WaitForSelectedPublisherMatch()) {
        MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
               "PublisherModule: aborting publish loop because selected DDS writer "
               "did not match a subscriber");
        return;
    }

    const auto deadline = clock::now() + std::chrono::seconds(opts_.duration_sec);
    auto nextTick = clock::now();

    while (running_ && clock::now() < deadline) {
        // Static fan-out by payload_bytes. Each type's branch is resolved
        // at compile time -- the only runtime cost over the single-type
        // loop is one `==` per iteration per non-matching type
        // (negligible: 7 compares at most).
        auto publishOne = [this, seq, &loanFailed, &publishFailed, &fallbackCount](auto typeTag) {
            using PlainT = typename decltype(typeTag)::type;
            auto& typedPub = std::get<TypedSlot<PlainT>>(slots_).typed_pub;
            auto loaned = typedPub->borrow_loaned_message();
            if (!loaned.is_valid()) {
                ++loanFailed;
                return;
            }
            if (!loaned.is_zero_copy()) {
                ++fallbackCount;
            }
            // Write the Plain bench fields DIRECTLY into the loaned SHM
            // chunk -- no intermediate heap object, no memcpy. The
            // generated FastCDR layout for our Plain types matches the
            // in-memory PlainT layout 1:1 (trivially-copyable, standard
            // layout), which is what makes this end-to-end zero-copy.
            FillBenchPlainPayload(*loaned, seq);
            if (!typedPub->publish(std::move(loaned))) {
                ++publishFailed;
            }
        };
        if (!DispatchByPayloadBytes(opts_.payload_bytes, publishOne)) {
            // Caught by the Setup() validation; defensive only.
            ++publishFailed;
        }
        ++seq;

        WaitForNextTick(nextTick, periodNs);
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo,
           "PublisherModule done: total_seq={} loan_failed={} publish_failed={} "
           "fallback={}",
           seq, loanFailed, publishFailed, fallbackCount);
}

} // namespace ibmw::samples::transport_benchmark::dds_loaned
