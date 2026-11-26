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

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

#include "c/util/type_support_base.h"
#include "cpp/transport/transport_context.h"
#include "cpp/transport/loaned_sample.h"
#include "cpp/transport/loaned_subscriber.h"
#include "engine/transport/transport_bus.h"
#ifdef IBMW_RETAINED_E2E_SHM
// shm_retained_loan_e2e: the same workloads on the self-developed shm driver
// (no RouDi; IBMW_SHM_ROOT / IBMW_SHM_DOMAIN select the discovery root).
#include "shm_ext/shm_bus.h"
#include "shm_ext/shm_transport_driver.h"
#else
#include "iceoryx_ext/iceoryx_bus.h"
#include "iceoryx_ext/iceoryx_transport_driver.h"
#endif
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace {

// Process exit codes besides 0 (pass) and 1 (usage).
constexpr int EXIT_CODE_SETUP_FAILED = 2; // register or attach failed
constexpr int EXIT_CODE_CHECK_FAILED = 3; // the run finished but its checks failed
// Program name plus the role argument.
constexpr int EXPECTED_ARGC = 2;
constexpr std::chrono::milliseconds COLLECTOR_STOP_POLL_INTERVAL{50};

std::atomic<bool> g_managedStop{false};
void ManagedSignal(int)
{
    g_managedStop.store(true);
}
void WaitForCollectorStop()
{
    if (std::getenv("MW_PERF_MANAGED") == nullptr) {
        return;
    }
    if (std::signal(SIGTERM, ManagedSignal) == SIG_ERR || std::signal(SIGINT, ManagedSignal) == SIG_ERR) {
        // Without the handlers SIGTERM still ends the process, only less gracefully.
        std::cerr << "warning: cannot install the stop handlers" << std::endl;
    }
    while (!g_managedStop.load()) {
        std::this_thread::sleep_for(COLLECTOR_STOP_POLL_INTERVAL);
    }
}

using namespace std::chrono_literals;
namespace core_transport = ibmw::runtime::core::transport;
#ifdef IBMW_RETAINED_E2E_SHM
namespace shm_ext = ibmw::extensions::shm_extension;
#else
namespace iox_ext = ibmw::extensions::iceoryx_extension;
#endif

constexpr std::string_view TOPIC = "/ibmw/e2e/frame_bundle";
constexpr std::string_view MESSAGE_TYPE = "ibmw.realsense/FrameBundleV1";
constexpr uint32_t MAGIC = 0x49424D57U;
constexpr uint32_t VERSION = 1U;
constexpr size_t PUBLISH_COUNT = 240U;
// Cache-line alignment of the loaned frame and its fixed payload size.
constexpr size_t FRAME_ALIGNMENT = 64;
constexpr size_t FRAME_PAYLOAD_BYTES = 256;
constexpr std::chrono::milliseconds PUBLISH_INTERVAL{25};
// After this frame the publisher pauses so the queue runs empty once the
// subscriber holds its retained loan.
constexpr uint64_t DROP_WINDOW_SEQUENCE = 25;
constexpr std::chrono::seconds DROP_WINDOW_PAUSE{1};

struct SerializedPayload {
    std::vector<uint8_t> bytes;
};

const ibmw_type_support_base_t* DirectTypeSupport()
{
    static const ibmw_string_view_t serializations[] = {{"cdr", 3}};
    static const ibmw_type_support_base_t support{
        .type_name = [](void*) { return ibmw_string_view_t{"ibmw.e2e/SerializedPayload", 26}; },
        .create = [](void*) -> void* { return new SerializedPayload; },
        .destroy = [](void*, void* value) { delete static_cast<SerializedPayload*>(value); },
        .copy = [](void*, const void* from,
                   void* to) { *static_cast<SerializedPayload*>(to) = *static_cast<const SerializedPayload*>(from); },
        .move =
            [](void*, void* from, void* to) {
                *static_cast<SerializedPayload*>(to) = std::move(*static_cast<SerializedPayload*>(from));
            },
        .serialize =
            [](void*, ibmw_string_view_t, const void* value, const ibmw_buffer_array_allocator_t* allocator,
               ibmw_buffer_array_t* buffers) {
                const auto& payload = *static_cast<const SerializedPayload*>(value);
                auto buffer = allocator->allocate(allocator->ctx, buffers, payload.bytes.size());
                if (buffer.data == nullptr || buffer.len < payload.bytes.size()) {
                    return false;
                }
                std::copy_n(payload.bytes.data(), payload.bytes.size(), static_cast<uint8_t*>(buffer.data));
                buffers->data[buffers->len - 1].len = payload.bytes.size();
                return true;
            },
        .deserialize = [](void*, ibmw_string_view_t, ibmw_buffer_array_view_t, void*) { return false; },
        .serialization_types_supported_num = [](void*) { return size_t{1}; },
        .serialization_types_supported_list = [](void*) { return serializations; },
        .custom_type_support_ptr = [](void*) -> const void* { return nullptr; },
        .msg_min_size = sizeof(SerializedPayload),
        .ctx = nullptr};
    return &support;
}

struct alignas(FRAME_ALIGNMENT) FrameBundle {
    uint32_t magic;
    uint32_t version;
    uint64_t sequence;
    uint32_t payloadSize;
    std::array<uint8_t, FRAME_PAYLOAD_BYTES> payload;
    uint32_t checksum;
};

static_assert(std::is_trivially_copyable_v<FrameBundle>);
static_assert((alignof(FrameBundle) & (alignof(FrameBundle) - 1U)) == 0U);

uint32_t Checksum(const FrameBundle& frame) noexcept
{
    uint32_t value = static_cast<uint32_t>(frame.sequence) ^ static_cast<uint32_t>(frame.sequence >> 32U) ^
                     frame.magic ^ frame.version ^ frame.payloadSize;
    for (size_t i = 0; i < frame.payloadSize; ++i) {
        value = (value * 16777619U) ^ frame.payload[i];
    }
    return value;
}

FrameBundle MakeFrame(uint64_t sequence) noexcept
{
    FrameBundle frame{};
    frame.magic = MAGIC;
    frame.version = VERSION;
    frame.sequence = sequence;
    frame.payloadSize = static_cast<uint32_t>(frame.payload.size());
    for (size_t i = 0; i < frame.payload.size(); ++i) {
        frame.payload[i] = static_cast<uint8_t>((sequence + i) & 0xFFU);
    }
    frame.checksum = Checksum(frame);
    return frame;
}

bool IsValid(const FrameBundle& frame, size_t size) noexcept
{
    return size == sizeof(FrameBundle) && frame.magic == MAGIC && frame.version == VERSION &&
           frame.payloadSize == frame.payload.size() && frame.checksum == Checksum(frame);
}

YAML::Node MakeConfig(bool publisher)
{
    YAML::Node root;
    YAML::Node driver;
#ifdef IBMW_RETAINED_E2E_SHM
    driver["type"] = "shm";
#else
    driver["type"] = "iceoryx";
#endif
    driver["options"] = YAML::Node(YAML::NodeType::Map);
    root["drivers"].push_back(driver);

    YAML::Node topic;
    topic["topic"] = std::string(TOPIC);
#ifdef IBMW_RETAINED_E2E_SHM
    topic["enable_drivers"].push_back("shm");
#else
    topic["enable_drivers"].push_back("iceoryx");
#endif
    topic["enable_filters"] = YAML::Node(YAML::NodeType::Sequence);
    root[publisher ? "publishers" : "subscribers"].push_back(topic);
    return root;
}

struct Runtime {
    explicit Runtime(std::string_view runtimeId, bool publisher)
    {
#ifdef IBMW_ENABLE_CORE_METRICS
        ibmw::runtime::core::observability::CoreMetricsController().Initialize(this);
#endif
#ifdef IBMW_RETAINED_E2E_SHM
        shm_ext::ShmBusOptions bus_options;
        bus_options.runtime_name = std::string(runtimeId);
        shmBus.Initialize(bus_options);
        auto concreteDriver = std::make_unique<shm_ext::ShmTransportDriver>(shmBus, "shm");
#else
        iceoryxBus.Initialize(sizeof(FrameBundle), runtimeId);
        auto concreteDriver = std::make_unique<iox_ext::IceoryxTransportDriver>(iceoryxBus);
#endif
        auto* concretePtr = concreteDriver.get();
        driver = concretePtr;
        std::unique_ptr<core_transport::TransportDriver> driver = std::move(concreteDriver);
        transportBus.RegisterTransportDriver(
            std::move(driver),
            core_transport::TransportDriverCapabilitiesV1{
                .shutdown_v1 = static_cast<core_transport::TransportShutdownCapabilityV1*>(concretePtr),
                .loaned_pod_registration_v1 =
                    static_cast<core_transport::LoanedPodRegistrationCapabilityV1*>(concretePtr),
                .retained_loan_v1 = static_cast<core_transport::RetainedLoanCapabilityV1*>(concretePtr)});
        transportBus.Initialize(MakeConfig(publisher));
    }

    ~Runtime()
    {
        if (!shutdown) {
            Shutdown();
        }
    }

    void Shutdown()
    {
        transportBus.Shutdown();
#ifdef IBMW_ENABLE_CORE_METRICS
        if (!ibmw::runtime::core::observability::CoreMetricsController().FinalizeSnapshot(this)) {
            std::cerr << "METRICS_FINAL_SNAPSHOT_FAIL\n";
        }
#endif
        shutdown = true;
    }

    void Start()
    {
        transportBus.Start();
#ifdef IBMW_ENABLE_CORE_METRICS
        ibmw::runtime::core::observability::CoreMetricsController().Start(this);
#endif
    }

#ifdef IBMW_RETAINED_E2E_SHM
    shm_ext::ShmBus shmBus;
    core_transport::TransportBus transportBus;
    shm_ext::ShmTransportDriver* driver = nullptr;
#else
    iox_ext::IceoryxBus iceoryxBus;
    core_transport::TransportBus transportBus;
    iox_ext::IceoryxTransportDriver* driver = nullptr;
#endif
    bool shutdown = false;
};

int RunPublisher()
{
    Runtime runtime("retained_e2e_pub", true);
    const auto& access = runtime.transportBus.GetBusAccess("retained_e2e_pub");
    ibmw::transport::TransportRef transport(access.NativeHandle());
    auto sender = transport.GetPublisher(TOPIC);
    if (!sender.RegisterLoanedPodTopic(MESSAGE_TYPE, sizeof(FrameBundle), alignof(FrameBundle))) {
        std::cerr << "RETAINED_E2E_PUBLISHER_FAIL reason=register\n";
        return EXIT_CODE_SETUP_FAILED;
    }

    runtime.Start();
    std::cout << "RETAINED_E2E_PUBLISHER_READY size=" << sizeof(FrameBundle) << " alignment=" << alignof(FrameBundle);
    std::cout << std::endl;

    size_t published = 0;
    size_t loanFailures = 0;
    for (uint64_t sequence = 1; sequence <= PUBLISH_COUNT; ++sequence) {
        auto sample = ibmw::transport::LoanedSample<FrameBundle>::Borrow(sender, MESSAGE_TYPE);
        if (!sample.is_valid() || sample.size_bytes() != sizeof(FrameBundle)) {
            ++loanFailures;
            std::this_thread::sleep_for(PUBLISH_INTERVAL);
            continue;
        }
        *sample = MakeFrame(sequence);
        if (ibmw::transport::LoanedSample<FrameBundle>::Publish(sender, std::move(sample))) {
            ++published;
        }
        // Force a queue-empty edge after the retained drop window. Older
        // iceoryx listeners only re-notify after data transitions back to ready.
        std::this_thread::sleep_for(sequence == DROP_WINDOW_SEQUENCE ? DROP_WINDOW_PAUSE : PUBLISH_INTERVAL);
    }

    runtime.Shutdown();
    std::cout << "RETAINED_E2E_PUBLISHER_DONE published=" << published << " loan_failures=" << loanFailures;
    std::cout << std::endl;
    return published == 0 ? EXIT_CODE_CHECK_FAILED : 0;
}

int RunDirectLoanWorkload()
{
    constexpr std::string_view topic = "/ibmw/e2e/direct_serialized";
    Runtime runtime("direct_loan_metrics_owner", true);
    const auto* support = DirectTypeSupport();
    core_transport::TransportInfo info{.msg_type = "ibmw.e2e/SerializedPayload",
                                       .topic_name = std::string(topic),
                                       .msg_type_support_ref = ibmw::util::TypeSupportRef(support)};
    core_transport::SendTypeWrapper registration{.info = info};
    auto* driver = runtime.driver;
    if (driver == nullptr || !driver->RegisterSendType(registration)) {
        std::cerr << "DIRECT_LOAN_FAIL reason=register\n";
        return EXIT_CODE_SETUP_FAILED;
    }
    runtime.Start();

    SerializedPayload payload;
    payload.bytes.resize(20000U, 0x5aU); // forces real 4K -> 8K -> 16K -> 32K retries
    ibmw::transport::Context context;
    context.SetSerializationType("cdr");
    core_transport::LoanedSampleHandle publishHandle{};
    core_transport::LoanedSampleHandle releaseHandle{};
    const bool publishLoan = driver->LoanSerializedSample(info, context, &payload, publishHandle);
    if (publishLoan) {
        driver->PublishLoaned(publishHandle);
    }
    const bool releaseLoan = driver->LoanSerializedSample(info, context, &payload, releaseHandle);
    if (releaseLoan) {
        driver->ReleaseLoaned(releaseHandle);
    }

    // A semantically invalid wire serialization name fails after the Reporter
    // attempt slot is incremented, exercising the terminal-failure path.
    ibmw::transport::Context invalidContext;
    invalidContext.SetSerializationType(std::string(256U, 'x'));
    core_transport::LoanedSampleHandle failedHandle{};
    const bool expectedFailure = !driver->LoanSerializedSample(info, invalidContext, &payload, failedHandle);
    WaitForCollectorStop();
    runtime.Shutdown();
    const bool pass = publishLoan && releaseLoan && expectedFailure;
    std::cout << "DIRECT_LOAN_WORKLOAD attempt=3 success=2 fail=1 "
                 "publish=1 release=1 pass=";
    std::cout << pass << std::endl;
    return pass ? 0 : EXIT_CODE_CHECK_FAILED;
}

struct SubscriberState {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<ibmw::transport::ReceivedLoan> heldLoan;
    std::thread::id callbackThread;
    size_t validCallbacks = 0;
    size_t invalidCallbacks = 0;
    size_t callbacksBeforeRelease = 0;
    uint64_t heldSequence = 0;
    std::atomic_bool released{false};
    std::atomic_bool crossThreadRelease{false};
    std::atomic_bool heldPayloadValid{false};
    std::atomic_size_t callbacksAfterRelease{0};
};

void OnRetainedFrame(SubscriberState& state, const FrameBundle& frame, size_t size,
                     ibmw::transport::ReceivedLoan&& loan)
{
    std::lock_guard lock(state.mutex);
    if (!IsValid(frame, size)) {
        ++state.invalidCallbacks;
        return;
    }
    ++state.validCallbacks;
    if (!state.heldLoan.has_value() && !state.released.load()) {
        state.callbackThread = std::this_thread::get_id();
        state.heldSequence = frame.sequence;
        state.heldLoan.emplace(std::move(loan));
#ifdef IBMW_RETAINED_E2E_SHM
        // The main thread and the releaser wait on this cv. notify_one
        // may wake only the main thread; the releaser then holds the
        // loan until its 7 s timeout, close to the publisher's end, so
        // recovery after the release is not guaranteed.
        state.cv.notify_all();
#else
        state.cv.notify_one();
#endif
    } else if (state.released.load()) {
        ++state.callbacksAfterRelease;
        state.cv.notify_one();
    }
}

void ReleaseHeldLoan(SubscriberState& state)
{
    std::unique_lock lock(state.mutex);
    if (!state.cv.wait_for(lock, 7s, [&state] { return state.heldLoan.has_value(); })) {
        return;
    }
    lock.unlock();
    std::this_thread::sleep_for(750ms);
    lock.lock();
    state.callbacksBeforeRelease = state.validCallbacks;
    auto loan = std::move(*state.heldLoan);
    state.heldLoan.reset();
    const auto* heldFrame = static_cast<const FrameBundle*>(loan.Data());
    state.heldPayloadValid =
        heldFrame != nullptr && heldFrame->sequence == state.heldSequence && IsValid(*heldFrame, loan.Size());
    state.crossThreadRelease = state.callbackThread != std::this_thread::get_id();
    state.released = true;
    lock.unlock();
    loan.Release();
    state.cv.notify_one();
    std::cout << "RETAINED_E2E_CROSS_THREAD_RELEASE ok=" << state.crossThreadRelease.load();
    std::cout << " payload_valid=" << state.heldPayloadValid.load() << std::endl;
}

int ReportSubscriberResult(const SubscriberState& state, bool closeOk)
{
    const bool dropWindow = state.callbacksBeforeRelease == 1;
    const bool recovery = state.callbacksAfterRelease.load() > 0;
    std::cout << "RETAINED_E2E_DROP_WINDOW ok=" << dropWindow;
    std::cout << " callbacks_before_release=" << state.callbacksBeforeRelease << std::endl;
    std::cout << "RETAINED_E2E_RECOVERY ok=" << recovery;
    std::cout << " callbacks_after_release=" << state.callbacksAfterRelease.load() << std::endl;

    const bool pass = closeOk && state.invalidCallbacks == 0 && state.validCallbacks >= 2 && state.released.load() &&
                      state.crossThreadRelease.load() && state.heldPayloadValid.load() && dropWindow && recovery;
    if (!pass) {
        std::cerr << "RETAINED_E2E_SUBSCRIBER_FAIL close=" << closeOk << " valid=" << state.validCallbacks;
        std::cerr << " invalid=" << state.invalidCallbacks << " released=" << state.released.load() << std::endl;
        return EXIT_CODE_CHECK_FAILED;
    }

    std::cout << "RETAINED_E2E_SUBSCRIBER_PASS valid=" << state.validCallbacks;
    std::cout << " invalid=" << state.invalidCallbacks << std::endl;
    return 0;
}

int RunSubscriber()
{
    Runtime runtime("retained_e2e_sub", false);
    const auto& access = runtime.transportBus.GetBusAccess("retained_e2e_sub");
    ibmw::transport::TransportRef transport(access.NativeHandle());
    auto receiver = transport.GetSubscriber(TOPIC);

    SubscriberState state;
    ibmw::transport::LoanedSubscription subscription;
    const bool attached = ibmw::transport::LoanedSubscriber<FrameBundle>::AttachLeaseBytes(
        receiver, MESSAGE_TYPE,
        [&state](const FrameBundle& frame, size_t size, ibmw::transport::ReceivedLoan loan) {
            OnRetainedFrame(state, frame, size, std::move(loan));
        },
        &subscription, ibmw::transport::RetainedLoanOptions{1});
    if (!attached) {
        std::cerr << "RETAINED_E2E_SUBSCRIBER_FAIL reason=attach\n";
        return EXIT_CODE_SETUP_FAILED;
    }

    std::thread releaser([&state] { ReleaseHeldLoan(state); });

    runtime.Start();
    std::cout << "RETAINED_E2E_SUBSCRIBER_READY max_outstanding=1" << std::endl;

    {
        std::unique_lock lock(state.mutex);
        state.cv.wait_for(lock, 10s, [&state] { return state.callbacksAfterRelease.load() > 0; });
    }
    releaser.join();

    WaitForCollectorStop();
    const bool closeOk = subscription.Close(3s);
    subscription.Reset();
    runtime.Shutdown();

    return ReportSubscriberResult(state, closeOk);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != EXPECTED_ARGC) {
        std::cerr << "usage: retained_loan_e2e publisher|subscriber|direct\n";
        return 1;
    }
    if (std::string_view(argv[1]) == "publisher") {
        return RunPublisher();
    }
    if (std::string_view(argv[1]) == "subscriber") {
        return RunSubscriber();
    }
    if (std::string_view(argv[1]) == "direct") {
        return RunDirectLoanWorkload();
    }
    std::cerr << "usage: retained_loan_e2e publisher|subscriber|direct\n";
    return 1;
}
