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
#include <string>

#include "type_support/dds/dds_transport.h"

namespace ibmw::samples::transport_benchmark::shm_loan_v2 {

namespace {

// Same topic as iox_loan_v2: the subscriber is iox_loan_v2's, unchanged.
constexpr std::string_view kTopic = "iox_bench_loan_v2_topic";

// Must match what RegisterSendType<T>() registered ("dds:" + type name).
template <typename T>
std::string MakeDdsMsgType()
{
    return std::string("dds:") + ibmw::dds::DdsTypeName<T>::get();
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

    // Setup() runs while the dispatcher is in Init, which is when both the
    // send type and the loaned POD topic must be registered.
    bool registered = ForEachBenchPlainType([this](auto typeTag) {
        using PlainT = typename decltype(typeTag)::type;
        auto& sender = std::get<SenderSlot<PlainT>>(senders_).sender;
        sender = core_.GetTransport().GetPublisher(std::string(kTopic));
        if (!ibmw::transport::RegisterSendType<PlainT>(sender)) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: RegisterSendType<{}> failed", PayloadSizeLabel(PlainT::kPayloadBytes));
            return false;
        }
        if (!sender.RegisterLoanedPodTopic(MakeDdsMsgType<PlainT>(), PlainT::kPayloadBytes, alignof(PlainT))) {
            MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelError,
                   "PublisherModule: RegisterLoanedPodTopic<{}> failed", PayloadSizeLabel(PlainT::kPayloadBytes));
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

// Identical to iox_loan_v2's loop, so latency deltas come from the transport.
void PublisherModule::PublishLoop()
{
    using clock = std::chrono::steady_clock;

    const auto periodNs =
        std::chrono::nanoseconds(static_cast<int64_t>(1'000'000'000ULL / std::max<uint32_t>(opts_.hz, 1)));
    const auto deadline = clock::now() + std::chrono::seconds(opts_.duration_sec);

    uint32_t seq = 0;
    uint64_t loanFailed = 0;
    auto nextTick = clock::now();

    while (running_ && clock::now() < deadline) {
        auto publishOne = [this, seq, &loanFailed](auto typeTag) {
            using PlainT = typename decltype(typeTag)::type;
            // Built once per size, so the hot path does no allocation.
            static const std::string msgType = MakeDdsMsgType<PlainT>();
            auto& sender = std::get<SenderSlot<PlainT>>(senders_).sender;
            auto sample = ibmw::transport::LoanedSample<PlainT>::Borrow(sender, msgType);
            if (!sample.is_valid()) {
                ++loanFailed;
            } else {
                FillBenchPlainPayload(*sample, seq);
                ibmw::transport::LoanedSample<PlainT>::Publish(sender, std::move(sample));
            }
        };
        if (!DispatchByPayloadBytes(opts_.payload_bytes, publishOne)) {
            // Caught by Setup() validation; defensive only.
        }
        ++seq;

        nextTick += periodNs;
        auto now = clock::now();
        if (nextTick > now) {
            std::this_thread::sleep_until(nextTick);
        } else {
            nextTick = now;
        }
    }

    MW_LOG(core_.GetLogger(), ibmw::common::util::kLogLevelInfo, "PublisherModule done: total_seq={} loan_failed={}",
           seq, loanFailed);
}

} // namespace ibmw::samples::transport_benchmark::shm_loan_v2
