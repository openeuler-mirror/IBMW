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

// Tests of the shm transport extension, continued from
// shm_transport_driver_test.cpp: the driver slot alias, listener threads,
// delivery before Start(), the operation gate, failure reporting, bus
// options and the shutdown / restart life cycle.

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "cpp/module_base.h"
#include "cpp/transport/transport_handle.h"
#include "cpp/util/buffer_array_allocator.h"
#include "engine/transport/transport_driver_dispatcher.h"
#include "shm_ext/global.h"
#include "shm_ext/iox_style_publisher.h"
#include "shm_ext/shm_bus.h"
#include "shm_ext/shm_ctx_publisher.h"
#include "shm_ext/shm_extension.h"
#include "shm_ext/shm_pod_publisher.h"
#include "shm_ext/shm_transport_driver.h"
#include "test_peer/shm_driver_test_support.h"
#include "test_util.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::shm_extension {
namespace {

using namespace std::chrono_literals;
using namespace test;

// ============================================================ driver slot

// Type-level stand-in for iceoryx_ext's driver (not built here): its slot is
// what a module typed for that driver compares against.
struct IceoryxDriverStandIn {
    static constexpr const char* kStableDriverId = "iceoryx";
};

template <class DriverT>
class SlotModule : public ibmw::Module {
    IBMW_USE_DRIVER(DriverT, driver_)

public:
    ibmw::ModuleDescriptor Info() const override { return {}; }
    bool Setup(ibmw::Runtime) override { return true; }
    bool Run() override { return true; }
    void Stop() override {}
    DriverT* driver_ = nullptr;
};

// What Engine does for each driver: BroadcastDriverSlot(td->Slot(), td).
template <class ModuleT>
void Broadcast(ModuleT& module, runtime::core::transport::TransportDriver& td)
{
    module.SetDriverSlot(td.Slot(), &td);
}

// EXT-31 Under the alias "iceoryx" IBMW_USE_DRIVER(ShmTransportDriver) binds,
// and a module typed for the iceoryx driver is not handed this object.
TEST_F(ShmDriverTest, AliasKeepsTypedDriverSlot)
{
    auto& d = Init(YAML::Node(), {}, "iceoryx");
    SlotModule<ShmTransportDriver> typed;
    Broadcast(typed, d);
    EXPECT_EQ(typed.driver_, &d);

    SlotModule<IceoryxDriverStandIn> iceoryxTyped;
    Broadcast(iceoryxTyped, d);
    EXPECT_EQ(iceoryxTyped.driver_, nullptr);
    EXPECT_NE(d.Slot(), IBMW_DRIVER_ID(IceoryxDriverStandIn));
}

// Routes every topic of dispatcher to d under the name "iceoryx".
void InitializeIceoryxDispatcher(transport::TransportDriverDispatcher& dispatcher, transport::TransportCatalog& catalog,
                                 ShmTransportDriver& d)
{
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"iceoryx"}}});
    dispatcher.SetSubTopicsDriversRules({{".*", {"iceoryx"}}});
    dispatcher.RegisterTransportDriver(
        &d, transport::TransportDriverCapabilitiesV1{
                .shutdown_v1 = static_cast<transport::TransportShutdownCapabilityV1*>(&d),
                .loaned_pod_registration_v1 = static_cast<transport::LoanedPodRegistrationCapabilityV1*>(&d),
                .retained_loan_v1 = static_cast<transport::RetainedLoanCapabilityV1*>(&d)});
    dispatcher.Initialize();
}

// EXT-32 The public loan API routes by name: under the alias a dispatcher
// configured for "iceoryx" loans, publishes and delivers through this driver.
TEST_F(ShmDriverTest, AliasServesDispatcherLoanApi)
{
    auto& d = Init(YAML::Node(), {}, "iceoryx");
    const std::string topic = UniqueTopic();
    const ibmw_string_view_t msgType{kIntType, sizeof(kIntType) - 1};

    transport::TransportCatalog catalog;
    transport::TransportDriverDispatcher dispatcher;
    InitializeIceoryxDispatcher(dispatcher, catalog, d);

    ASSERT_TRUE(dispatcher.RegisterLoanedPodTopic(transport::RegisterLoanedPodAccessInfoWrapper{.pkg_path = "pkg",
                                                                                                .module_name = "module",
                                                                                                .topic_name = topic,
                                                                                                .msg_type = msgType,
                                                                                                .initial_size_hint = 8,
                                                                                                .alignment = 8}));
    std::atomic<uint64_t> received{0};
    ibmw::transport::LoanedMessageCallback callback(
        [&received](const ibmw_transport_context_base_t*, const void* payload, size_t size, ibmw_function_base_t*) {
            uint64_t v = 0;
            if (size >= sizeof(v)) {
                std::copy_n(static_cast<const char*>(payload), sizeof(v), reinterpret_cast<char*>(&v));
            }
            received.store(v);
        });
    ASSERT_TRUE(
        dispatcher.AttachLoaned(transport::MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                           .module_name = "module",
                                                                           .topic_name = topic,
                                                                           .msg_type_support = IntTypeSupport(),
                                                                           .callback = callback.NativeHandle()}));
    StopGuard stop{this};
    dispatcher.Start();
    ASSERT_TRUE(WaitFor([this, &topic] { return HasSubscribers(PodUrl(topic, kIntType)); }));

    auto handle = dispatcher.Loan(transport::LoanAccessInfoWrapper{.pkg_path = "pkg",
                                                                   .module_name = "module",
                                                                   .topic_name = topic,
                                                                   .msg_type = msgType,
                                                                   .requested_size = sizeof(uint64_t),
                                                                   .mode = transport::LoanMode::kPodOnly});
    ASSERT_EQ(handle.source_driver, &d);
    ASSERT_NE(handle.user_payload_ptr, nullptr);
    const uint64_t value = 0x51;
    std::copy_n(reinterpret_cast<const char*>(&value), sizeof(value), static_cast<char*>(handle.user_payload_ptr));
    dispatcher.PublishLoaned(handle);
    EXPECT_TRUE(WaitFor([&received] { return received.load() == value; }));
}

// ============================================================ listener threads

struct CallbackThreadProbe {
    std::mutex mu;
    std::vector<std::thread::id> threads;
    bool all_bound = true;
    int expected_cpu = -1;

    void Record()
    {
        cpu_set_t set;
        CPU_ZERO(&set);
        const bool ok =
            ::sched_getaffinity(0, sizeof(set), &set) == 0 && CPU_COUNT(&set) == 1 && CPU_ISSET(expected_cpu, &set);
        std::lock_guard<std::mutex> lock(mu);
        all_bound = all_bound && ok;
        threads.push_back(std::this_thread::get_id());
    }
    size_t Count()
    {
        std::lock_guard<std::mutex> lock(mu);
        return threads.size();
    }
};

// The highest allowed CPU that a thread can be bound to alone. Not simply the
// highest allowed one: for a non-root process the OHOS device kernel widens a
// request within CPUs 12-19 to 4-19 and still returns 0. Each candidate is
// tried on a scratch thread, so the test thread keeps its affinity.
int LastExactlyBindableCpu()
{
    cpu_set_t set;
    CPU_ZERO(&set);
    if (::sched_getaffinity(0, sizeof(set), &set) != 0) {
        return -1;
    }
    for (int cpu = CPU_SETSIZE - 1; cpu >= 0; --cpu) {
        if (!CPU_ISSET(cpu, &set) || static_cast<unsigned>(cpu) >= std::thread::hardware_concurrency()) {
            continue;
        }
        bool exact = false;
        std::thread([cpu, &exact] {
            cpu_set_t one;
            CPU_ZERO(&one);
            CPU_SET(cpu, &one);
            cpu_set_t now;
            CPU_ZERO(&now);
            exact = ::sched_setaffinity(0, sizeof(one), &one) == 0 && ::sched_getaffinity(0, sizeof(now), &now) == 0 &&
                    CPU_EQUAL(&now, &one);
        }).join();
        if (exact) {
            return cpu;
        }
    }
    return -1;
}

// Registers 257 POD subscribers recording into probe, and their publishers.
void RegisterProbedPods(ShmTransportDriver& d, CallbackThreadProbe& probe, std::vector<transport::TransportInfo>& pods)
{
    constexpr int kPodSubscribers = 257;
    for (int i = 0; i < kPodSubscribers; ++i) {
        pods.push_back(IntInfo(UniqueTopic("/" + std::to_string(i))));
        ASSERT_TRUE(d.RegisterPodSubscriber(pods.back().topic_name, kIntType,
                                            [&probe](const void*, size_t) { probe.Record(); }));
    }
    for (const auto& info : pods) {
        ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    }
}

// EXT-33 listener_thread_bind_cpu covers every subscriber kind and every pool
// thread, and is in effect before the first callback of each thread.
TEST_F(ShmDriverTest, ListenerThreadOptionsCoverEveryKindAndThread)
{
    const int cpu = LastExactlyBindableCpu();
    ASSERT_GE(cpu, 0) << "no CPU accepts a single-CPU affinity";
    RecordProperty("bind_cpu", cpu);
    std::printf("EXT-33 bind_cpu=%d\n", cpu);
    YAML::Node options;
    options["listener_thread_bind_cpu"].push_back(cpu);
    auto& d = Init(options);

    CallbackThreadProbe probe;
    probe.expected_cpu = cpu;
    // One listener thread serves 256 subscribers; the 257th needs a second one.
    std::vector<transport::TransportInfo> pods;
    ASSERT_NO_FATAL_FAILURE(RegisterProbedPods(d, probe, pods));

    const auto stdInfo = IntInfo(UniqueTopic("/std"));
    Received rx;
    ASSERT_TRUE(d.RegisterSendType(SendType(stdInfo)));
    ASSERT_TRUE(d.OnMessage(Handler(stdInfo, &rx, [&probe] { probe.Record(); })));

    const auto loanedInfo = IntInfo(UniqueTopic("/loaned"));
    ASSERT_TRUE(d.EnsurePodTopic(loanedInfo.topic_name, kIntType, 8, 8));
    transport::LoanedMessageHandlerWrapper loaned;
    loaned.info = loanedInfo;
    loaned.callback = [&probe](const ibmw_transport_context_base_t*, const void*, size_t, std::function<void()>&&) {
        probe.Record();
    };
    ASSERT_TRUE(d.AttachLoaned(loaned));

    const auto retainedInfo = IntInfo(UniqueTopic("/retained"));
    ASSERT_TRUE(d.EnsurePodTopic(retainedInfo.topic_name, kIntType, 8, 8));
    auto retainedWrapper = loaned;
    retainedWrapper.info = retainedInfo;
    auto retained = d.AttachLoanedRetained(retainedWrapper, {.max_outstanding = 1});
    ASSERT_NE(retained, nullptr);

    StopGuard stop{this};
    d.Start();
    EXPECT_GE(bus_->ListenerThreads(), 2u);
    // Which subscriptions share a thread is unspecified: publish to all of them.
    pods.push_back(loanedInfo);
    pods.push_back(retainedInfo);
    for (const auto& info : pods) {
        ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(PodUrl(info.topic_name, kIntType)); }));
        PublishPod(d, info, 1);
    }
    ASSERT_TRUE(WaitFor([this, &stdInfo] { return HasSubscribers(StdUrl(stdInfo.topic_name, kIntType)); }));
    SendInt(stdInfo, 1);
    ASSERT_TRUE(WaitFor([&probe, &pods] { return probe.Count() == pods.size() + 1; }));

    std::lock_guard<std::mutex> lock(probe.mu);
    EXPECT_TRUE(probe.all_bound);
    std::set<std::thread::id> distinct(probe.threads.begin(), probe.threads.end());
    EXPECT_GE(distinct.size(), 2u);
}

// ============================================================ delivery gate

struct PodValues {
    std::mutex mu;
    std::vector<uint64_t> values;
    std::atomic<size_t> count{0};
    std::vector<uint64_t> Snapshot()
    {
        std::lock_guard<std::mutex> lock(mu);
        return values;
    }
};

ShmTransportDriver::PodMessageCallback RecordPod(PodValues* out)
{
    return [out](const void* payload, size_t) {
        uint64_t v;
        std::copy_n(static_cast<const char*>(payload), sizeof(v), reinterpret_cast<char*>(&v));
        std::lock_guard<std::mutex> lock(out->mu);
        out->values.push_back(v);
        out->count.fetch_add(1);
    };
}

// EXT-34 Default delivery: no callback runs before Start(); of the samples sent
// meanwhile the newest one is delivered right after Start().
TEST_F(ShmDriverTest, NoDeliveryBeforeStartKeepsNewestSample)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    PodValues rx;
    ASSERT_TRUE(d.RegisterPodSubscriber(info.topic_name, kIntType, RecordPod(&rx)));
    StopGuard stop{this};
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(PodUrl(info.topic_name, kIntType)); }));
    for (uint64_t v = 1; v <= 3; ++v) {
        PublishPod(d, info, v);
    }
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(rx.count.load(), 0u);
    EXPECT_EQ(bus_->ListenerThreads(), 0u);

    d.Start();
    ASSERT_TRUE(WaitFor([&rx] { return rx.count.load() == 1; }));
    EXPECT_EQ(rx.Snapshot(), std::vector<uint64_t>{3});
    PublishPod(d, info, 4);
    ASSERT_TRUE(WaitFor([&rx] { return rx.count.load() == 2; }));
}

constexpr char kLosslessOptions[] =
    "{benchmark_profile: core_metrics_e2e_lossless_v1, publisher_too_slow_policy: WAIT_FOR_CONSUMER, "
    "subscriber_queue_full_policy: BLOCK_PRODUCER, subscriber_queue_capacity: 256}";

// EXT-35 Lossless delivery: every sample sent before Start() arrives in order.
TEST_F(ShmDriverTest, LosslessSamplesBeforeStartAreDeliveredInOrder)
{
    auto& d = Init(YAML::Load(kLosslessOptions));
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    PodValues rx;
    ASSERT_TRUE(d.RegisterPodSubscriber(info.topic_name, kIntType, RecordPod(&rx)));
    StopGuard stop{this};
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(PodUrl(info.topic_name, kIntType)); }));
    std::vector<uint64_t> sent;
    for (uint64_t v = 1; v <= 20; ++v) {
        PublishPod(d, info, v);
        sent.push_back(v);
    }
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(rx.count.load(), 0u);
    d.Start();
    ASSERT_TRUE(WaitFor([&rx, &sent] { return rx.count.load() == sent.size(); }));
    EXPECT_EQ(rx.Snapshot(), sent);
}

// EXT-36 Handlers can be added to a URL while another driver already publishes
// to it: delivery starts only after all of them are registered.
TEST_F(ShmDriverTest, HandlersRegisterSafelyWhileSamplesArrive)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());

    ShmBus otherBus;
    otherBus.Initialize({});
    ShmTransportDriver other(otherBus);
    other.Initialize(YAML::Node());
    ASSERT_TRUE(other.RegisterSendType(SendType(info)));
    other.Start();

    std::atomic_bool halt{false};
    JoiningThread sender([&halt, &info, &other] {
        IntMsg msg{7};
        auto ctx = PubContext();
        while (!halt.load()) {
            transport::MessageFrame frame{.info = info, .msg_ptr = &msg, .ctx_ref = ctx};
            other.Send(frame);
            std::this_thread::sleep_for(100us);
        }
    });

    Received first;
    Received second;
    std::vector<std::unique_ptr<Received>> more;
    ASSERT_TRUE(d.OnMessage(Handler(info, &first)));
    std::this_thread::sleep_for(20ms);
    ASSERT_TRUE(d.OnMessage(Handler(info, &second)));
    for (int i = 0; i < 20; ++i) {
        more.push_back(std::make_unique<Received>());
        ASSERT_TRUE(d.OnMessage(Handler(info, more.back().get())));
    }
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(first.calls.load(), 0);
    EXPECT_EQ(second.calls.load(), 0);

    StopGuard stop{this, [&halt] { halt = true; }};
    d.Start();
    EXPECT_TRUE(WaitFor([&first, &second] { return first.calls.load() > 0 && second.calls.load() > 0; }));
    EXPECT_TRUE(WaitFor([&more] { return more.back()->calls.load() > 0; }));
    halt = true;
}

// EXT-37 A lossless producer filling the queue of a subscriber that never
// started blocks like behind a slow consumer; shutdown without Start() frees it
// and no callback ever runs.
TEST_F(ShmDriverTest, ShutdownBeforeStartUnblocksProducer)
{
    auto& d = Init(YAML::Load(kLosslessOptions));
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    PodValues rx;
    ASSERT_TRUE(d.RegisterPodSubscriber(info.topic_name, kIntType, RecordPod(&rx)));
    const auto url = PodUrl(info.topic_name, kIntType);
    ASSERT_TRUE(WaitFor([this, &url] { return HasSubscribers(url); }));
    auto* pub = Publisher(url);
    ASSERT_NE(pub, nullptr);

    std::atomic_uint64_t published{0};
    JoiningThread producer([&d, &info, &published] {
        for (uint64_t v = 1; v <= 300; ++v) {
            transport::LoanedSampleHandle h;
            if (!d.LoanSample(info, sizeof(v), transport::LoanMode::kPodOnly, nullptr, h)) {
                return;
            }
            std::copy_n(reinterpret_cast<const char*>(&v), sizeof(v), static_cast<char*>(h.user_payload_ptr));
            d.PublishLoaned(h);
            published.fetch_add(1);
        }
    });
    ASSERT_TRUE(WaitFor([&pub] { return pub->Stats().blocked > 0; }));
    EXPECT_EQ(published.load(), 256u);

    ASSERT_TRUE(d.TryPrepareShutdown(5s));
    d.Shutdown();
    producer = JoiningThread();
    EXPECT_EQ(rx.count.load(), 0u);
    EXPECT_EQ(bus_->PublisherCount(), 0u);
    EXPECT_EQ(bus_->SubscriptionCount(), 0u);
}

// ============================================================ retained limit

// EXT-38 max_outstanding 256 leaves no spare held slot: a sample over the limit
// must not stay queued forever. It is dropped on the next release, and the
// subscription keeps delivering.
TEST_F(ShmDriverTest, RetainedAtMaxLimitDoesNotStrandSamples)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    RetainedProbe probe;
    ShmSubscriptionOptions options;
    options.retained = true;
    options.max_outstanding = shm::kMaxChunksHeldPerSubscriber;
    auto sub = bus_->RegisterSubscriber(
        PodUrl(info.topic_name, kIntType),
        [&probe](const void* p, size_t, std::function<void()>&& release) {
            uint64_t v;
            std::copy_n(static_cast<const char*>(p), sizeof(v), reinterpret_cast<char*>(&v));
            std::lock_guard<std::mutex> lock(probe.mu);
            probe.values.push_back(v);
            probe.releases.push_back(std::move(release));
        },
        options);
    StopGuard stop{this, [&probe] { probe.ReleaseAll(); }};
    d.Start();
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(PodUrl(info.topic_name, kIntType)); }));

    for (uint64_t v = 1; v <= shm::kMaxChunksHeldPerSubscriber; ++v) {
        PublishPod(d, info, v);
        ASSERT_TRUE(WaitFor([&probe, &v] { return probe.Count() == v; }));
    }
    EXPECT_EQ(sub->Outstanding(), size_t{shm::kMaxChunksHeldPerSubscriber});

    PublishPod(d, info, 1000); // over the limit, finds every held slot taken
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(probe.Count(), size_t{shm::kMaxChunksHeldPerSubscriber});
    EXPECT_EQ(sub->Stats().takes, uint64_t{shm::kMaxChunksHeldPerSubscriber});

    probe.ReleaseOne();
    EXPECT_TRUE(WaitFor([&sub] { return sub->Dropped() == 1; }));
    EXPECT_EQ(sub->Stats().takes, uint64_t{shm::kMaxChunksHeldPerSubscriber} + 1);
    EXPECT_EQ(probe.Count(), size_t{shm::kMaxChunksHeldPerSubscriber});

    PublishPod(d, info, 2000); // a released slot serves the next sample
    ASSERT_TRUE(WaitFor([&probe] { return probe.Count() == size_t{shm::kMaxChunksHeldPerSubscriber} + 1; }));
    std::lock_guard<std::mutex> lock(probe.mu);
    EXPECT_EQ(probe.values.back(), 2000u);
}

// ============================================================ hot path lifetime

// EXT-39 A releaser on the lock-free path never touches the gate after a waiter
// saw it idle: the gate is freed immediately (ASan/TSan judge this).
TEST(ShmGateTest, ReleaseNeverOvertakesWaiterThatFreesTheGate)
{
    for (int i = 0; i < 2000; ++i) {
        auto gate = std::make_unique<ShmOperationGate>();
        auto lease = gate->TryAcquire();
        ASSERT_TRUE(lease);
        std::atomic_bool go{false};
        JoiningThread releaser([&go, l = std::move(lease)]() mutable {
            while (!go.load()) {
            }
            l = ShmOperationGate::Lease();
        });
        if (i % 2 == 0) {
            go = true; // both orders of release and Close
        }
        gate->Close();
        go = true;
        ASSERT_TRUE(gate->WaitIdle(std::chrono::steady_clock::now() + 10s));
        gate.reset();
    }
}

// EXT-59 Leases held by threads on different stripes: the gate stays busy
// until the last one is released, whichever stripe it holds, and a lease
// moved to another thread gives back to the stripe it took from.
TEST(ShmGateTest, StripedLeasesKeepTheGateBusyUntilAllAreReleased)
{
    constexpr size_t kThreads = ShmOperationGate::kStripes + 3; // some stripes shared
    ShmOperationGate gate;
    std::vector<ShmOperationGate::Lease> leases(kThreads);
    {
        std::vector<JoiningThread> threads;
        for (size_t i = 0; i < kThreads; ++i) {
            threads.emplace_back([&gate, &lease = leases[i]] { lease = gate.TryAcquire(); });
        }
    }
    for (const auto& lease : leases) {
        ASSERT_TRUE(lease);
    }
    EXPECT_EQ(gate.Active(), kThreads);
    gate.Close();
    EXPECT_FALSE(gate.TryAcquire());
    EXPECT_EQ(gate.Active(), kThreads); // refused acquires leave no count behind
    // Released in reverse on other threads than the ones that acquired them.
    for (size_t i = kThreads; i-- > 1;) {
        JoiningThread([l = std::move(leases[i])]() mutable { l = ShmOperationGate::Lease(); });
        EXPECT_FALSE(gate.WaitIdle(std::chrono::steady_clock::now())) << i;
        EXPECT_EQ(gate.Active(), i);
    }
    JoiningThread waiter([&gate] { EXPECT_TRUE(gate.WaitIdle(std::chrono::steady_clock::now() + 10s)); });
    std::this_thread::sleep_for(5ms);
    leases[0] = ShmOperationGate::Lease();
    // waiter joins here: it saw the last release (notify or its next poll slice)
}

// Holder thread of CloseRacingStripedAcquiresNeverReadsIdleEarly: takes and
// drops leases until stopped, counted in admitted after its first lease.
void HoldLeasesUntilStopped(const std::atomic_bool& stop, ShmOperationGate& gate, std::atomic_size_t& held,
                            std::atomic_int* touched, std::atomic_size_t& admitted)
{
    bool counted = false;
    while (!stop.load()) {
        auto lease = gate.TryAcquire();
        if (!lease) {
            std::this_thread::yield();
            continue;
        }
        held.fetch_add(1);
        touched->fetch_add(1);
        std::this_thread::yield(); // widen the window Close() must not miss
        touched->fetch_sub(1);
        held.fetch_sub(1);
        if (!counted) {
            counted = true;
            admitted.fetch_add(1);
        }
    }
}

// EXT-60 Close() racing acquires on every stripe: the gate reads idle only
// when no admitted lease is held. Holders touch a heap object that is freed as
// soon as WaitIdle succeeds, so under ASan a holder still inside its lease is a
// use after free; the held count catches it in plain builds.
TEST(ShmGateTest, CloseRacingStripedAcquiresNeverReadsIdleEarly)
{
    constexpr size_t kThreads = ShmOperationGate::kStripes;
    for (int round = 0; round < 200; ++round) {
        auto gate = std::make_unique<ShmOperationGate>();
        auto* touched = new std::atomic_int{0};
        std::atomic_size_t held{0};
        std::atomic_size_t admitted{0};
        std::atomic_bool stop{false};
        std::vector<JoiningThread> threads;
        for (size_t t = 0; t < kThreads; ++t) {
            threads.emplace_back([&stop, &gate, &held, &touched, &admitted] {
                HoldLeasesUntilStopped(stop, *gate, held, touched, admitted);
            });
        }
        while (admitted.load() < kThreads) {
            std::this_thread::yield(); // every round really races
        }
        gate->Close();
        const bool idle = gate->WaitIdle(std::chrono::steady_clock::now() + 10s);
        const size_t heldAtIdle = held.load();
        if (idle) {
            delete touched; // a holder still inside its lease now touches freed memory
        }
        stop = true;
        threads.clear(); // also on failure, so the test fails instead of hanging
        if (!idle) {
            delete touched;
        }
        ASSERT_TRUE(idle);
        EXPECT_EQ(heldAtIdle, 0u);
        EXPECT_EQ(gate->Active(), 0u);
    }
}

// Sender thread of ShutdownRacesConcurrentSendAndLoans: sends value and
// publishes a POD loan on info until halted, counting each round in ops.
void SendAndLoanUntilHalted(ShmTransportDriver& d, const transport::TransportInfo& info, int32_t value,
                            const std::atomic_bool& halt, std::atomic_uint64_t& ops)
{
    IntMsg msg{value};
    auto ctx = PubContext();
    while (!halt.load(std::memory_order_relaxed)) {
        transport::MessageFrame frame{.info = info, .msg_ptr = &msg, .ctx_ref = ctx};
        d.Send(frame);
        transport::LoanedSampleHandle h;
        if (d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, h)) {
            d.PublishLoaned(h);
        }
        ops.fetch_add(1, std::memory_order_relaxed);
    }
}

// EXT-40 Shutdown under concurrent multi-topic Send and handle publishing: every
// counted operation finished before anything is freed, on the fast paths too.
TEST_F(ShmDriverTest, ShutdownRacesConcurrentSendAndLoans)
{
    for (int round = 0; round < 10; ++round) {
        driver_.reset();
        auto& d = Init();
        constexpr int kTopics = 8;
        std::vector<transport::TransportInfo> infos;
        for (int i = 0; i < kTopics; ++i) {
            infos.push_back(IntInfo(UniqueTopic("/" + std::to_string(i))));
            ASSERT_TRUE(d.RegisterSendType(SendType(infos.back())));
            ASSERT_TRUE(d.EnsurePodTopic(infos.back().topic_name, kIntType, 64, 8));
        }
        d.Start();
        std::atomic_bool halt{false};
        std::atomic_uint64_t ops{0};
        std::vector<JoiningThread> threads;
        for (int t = 0; t < kTopics; ++t) {
            threads.emplace_back([&halt, &infos, &d, &ops, t] { SendAndLoanUntilHalted(d, infos[t], t, halt, ops); });
        }
        auto haltThreads = [&halt, &threads] {
            halt = true;
            threads.clear();
        };
        StopGuard stop{this, haltThreads};
        ASSERT_TRUE(WaitFor([&ops] { return ops.load() > 50; }));
        ASSERT_TRUE(d.TryPrepareShutdown(10s));
        d.Shutdown();
        EXPECT_EQ(bus_->PublisherCount(), 0u);
        const uint64_t atShutdown = ops.load();
        ASSERT_TRUE(WaitFor([&ops, &atShutdown] { return ops.load() > atShutdown + 50; })); // refused, not crashed
        haltThreads();
        EXPECT_EQ(d.SendFailures(), 0u);
    }
}

// EXT-41 Waits are bounded by their steady deadline, also when already past it.
TEST(ShmGateTest, WaitsRespectDeadline)
{
    ShmOperationGate gate;
    auto lease = gate.TryAcquire();
    gate.Close();
    EXPECT_FALSE(gate.TryAcquire());
    auto begin = std::chrono::steady_clock::now();
    EXPECT_FALSE(gate.WaitIdle(begin - 1s));
    EXPECT_FALSE(gate.WaitIdle(std::chrono::steady_clock::now() + 30ms));
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    EXPECT_GE(elapsed, 30ms);
    EXPECT_LT(elapsed, 5s);
    lease = ShmOperationGate::Lease();
    EXPECT_TRUE(gate.WaitIdle(std::chrono::steady_clock::now() + 5s));
}

// ============================================================ send failures

// Counts what reaches the extension's logger; undone on destruction. Set()
// also copies the level into the logger's fallback, so the destructor puts the
// previous level back first: otherwise every later test would log at ERROR
// only, and how much a run logs would depend on the test order.
class ScopedLogCounter {
public:
    ScopedLogCounter() : previous_level_(g_logger.Get().GetLogLevel())
    {
        g_logger.Set(ibmw::logger::LoggerRef(&base_));
    }
    ~ScopedLogCounter()
    {
        g_logger.Set(ibmw::logger::LoggerRef(&restore_base_));
        g_logger.Set(ibmw::logger::LoggerRef());
    }
    uint64_t Errors() const { return errors_.load(); }
    std::string Last()
    {
        std::lock_guard<std::mutex> lock(mu_);
        return last_;
    }

private:
    ibmw_logger_base_t base_{
        .get_log_level = [](void*) -> ibmw_log_level_t { return IBMW_LOG_LEVEL_ERROR; },
        .log =
            [](void* ctx, ibmw_log_level_t, uint32_t, const char*, const char*, const char* data, size_t size) {
                auto* self = static_cast<ScopedLogCounter*>(ctx);
                self->errors_.fetch_add(1);
                std::lock_guard<std::mutex> lock(self->mu_);
                self->last_.assign(data, size);
            },
        .ctx = this};
    const uint32_t previous_level_;
    ibmw_logger_base_t restore_base_{
        .get_log_level = [](void* ctx) -> ibmw_log_level_t {
            return static_cast<ibmw_log_level_t>(static_cast<ScopedLogCounter*>(ctx)->previous_level_);
        },
        .log = [](void*, ibmw_log_level_t, uint32_t, const char*, const char*, const char*, size_t) {},
        .ctx = this};
    std::atomic_uint64_t errors_{0};
    std::mutex mu_;
    std::string last_;
};

// EXT-42 Failing sends are counted one by one and logged at most once a second.
TEST_F(ShmDriverTest, SendFailuresAreCountedAndRateLimited)
{
    auto& d = Init();
    StopGuard stop{this};
    d.Start();
    const auto unregistered = IntInfo(UniqueTopic());
    ScopedLogCounter logs;
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        SendInt(unregistered, i);
    }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - begin);
    EXPECT_EQ(d.SendFailures(), 1000u);
    EXPECT_GE(logs.Errors(), 1u);
    EXPECT_LE(logs.Errors(), static_cast<uint64_t>(seconds.count()) + 2);
    EXPECT_EQ(d.SendFailureLogsSuppressed(), 1000u - logs.Errors());
    EXPECT_NE(logs.Last().find("not registered"), std::string::npos) << logs.Last();

    // The next period logs again and says how much went unlogged.
    std::this_thread::sleep_for(1100ms);
    const auto before = logs.Errors();
    SendInt(unregistered, 0);
    EXPECT_EQ(logs.Errors(), before + 1);
    EXPECT_NE(logs.Last().find("1001 send failures"), std::string::npos) << logs.Last();

    const auto report = d.GenInitializationReport();
    std::map<std::string, std::string> rows(report.begin(), report.end());
    EXPECT_EQ(rows["send failures"], "1001");
    EXPECT_EQ(rows["send failure logs suppressed"], std::to_string(d.SendFailureLogsSuppressed()));
}

// ============================================================ configuration

// Sets an environment variable for one scope.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name)
    {
        if (const char* v = std::getenv(name)) {
            old_ = v;
        }
        ::setenv(name, value, 1);
    }
    ~ScopedEnv()
    {
        if (old_) {
            ::setenv(name_, old_->c_str(), 1);
        } else {
            ::unsetenv(name_);
        }
    }

private:
    const char* name_;
    std::optional<std::string> old_;
};

std::string InitializeError(ShmBus& bus, const ShmBusOptions& options)
{
    try {
        bus.Initialize(options);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

// EXT-43 Invalid location settings fail Initialize with an error that names
// them, and the report shows the location in effect.
TEST_F(ShmDriverTest, InvalidLocationIsReportedClearly)
{
    {
        ScopedEnv env("IBMW_SHM_GROUP", "not-a-gid");
        ShmBus bus;
        const auto error = InitializeError(bus, {});
        EXPECT_NE(error.find("IBMW_SHM_GROUP"), std::string::npos) << error;
    }
    {
        ShmBus bus;
        ShmBusOptions options;
        options.domain = std::string(33, 'd');
        const auto error = InitializeError(bus, options);
        EXPECT_NE(error.find("domain"), std::string::npos) << error;
    }
    // The runtime must already run for the next check: as the first test of a
    // process (e.g. --gtest_shuffle) the group request would start it in group
    // mode instead and break every later test.
    auto& d = Init();
    {
        // A numeric group selects another service directory than the running one.
        ShmBus bus;
        ShmBusOptions options;
        options.group = ::getegid();
        const auto error = InitializeError(bus, options);
        EXPECT_NE(error.find("group '" + std::to_string(::getegid()) + "'"), std::string::npos) << error;
    }
    const auto report = d.GenInitializationReport();
    std::map<std::string, std::string> rows(report.begin(), report.end());
    const std::string dir = shm::Runtime::ServiceDirectory();
    ASSERT_FALSE(rows["domain"].empty());
    EXPECT_EQ(dir.substr(dir.size() - rows["domain"].size() - 1), "." + rows["domain"]);
}

// EXT-44 YAML group and require_read_only reach the bus, the runtime and the
// publisher options; invalid values are refused with a clear error.
TEST(ShmExtensionOptionsTest, GroupAndRequireReadOnly)
{
    auto parsed = ParseShmExtensionOptions(YAML::Load("{group: 1234, require_read_only: true, domain: d}"));
    ASSERT_TRUE(parsed.group.has_value());
    EXPECT_EQ(*parsed.group, 1234u);
    EXPECT_TRUE(parsed.require_read_only);
    const auto busOptions = MakeShmBusOptions(parsed);
    EXPECT_EQ(busOptions.group, std::optional<gid_t>(1234));
    EXPECT_TRUE(busOptions.require_read_only);
    EXPECT_TRUE(MakeShmPublisherOptions(busOptions, {}).require_read_only);

    auto defaults = ParseShmExtensionOptions(YAML::Load("{domain: d}"));
    EXPECT_FALSE(defaults.group.has_value());
    EXPECT_FALSE(defaults.require_read_only);
    EXPECT_FALSE(MakeShmPublisherOptions(MakeShmBusOptions(defaults), {}).require_read_only);

    for (const char* bad : {"{group: staff}", "{group: -1}", "{group: 4294967295}", "{group: 4294967296}",
                            "{group: 1.5}", "{group: \"\"}", "{group: [1]}", "{group: {a: 1}}"}) {
        try {
            (void)ParseShmExtensionOptions(YAML::Load(bad));
            ADD_FAILURE() << bad << " was accepted";
        } catch (const std::runtime_error& e) {
            EXPECT_NE(std::string(e.what()).find("numeric gid"), std::string::npos) << bad << ": " << e.what();
        }
    }
    EXPECT_FALSE(ParseShmGroupId("+1").has_value());
    EXPECT_FALSE(ParseShmGroupId(" 1").has_value());
    EXPECT_EQ(ParseShmGroupId("0"), std::optional<gid_t>(0));
    EXPECT_EQ(ParseShmGroupId("4294967294"), std::optional<gid_t>(4294967294u));
}

// EXT-61 driver_name collisions: the engine routes a name to the first driver
// registered with it, so shm_extension refuses a name that the built-in local
// transport or another configured "<name>_extension" also registers.
TEST(ShmExtensionOptionsTest, DriverNameConflict)
{
    const std::vector<std::string> both = {"shm_extension", "iceoryx_extension"};
    EXPECT_EQ(FindDriverNameConflict("iceoryx", both), "extension 'iceoryx_extension'");
    EXPECT_EQ(FindDriverNameConflict("iceoryx", {"iceoryx_extension", "shm_extension"}),
              "extension 'iceoryx_extension'");
    EXPECT_EQ(FindDriverNameConflict("shm", both), "");
    EXPECT_EQ(FindDriverNameConflict("iceoryx", {"shm_extension"}), "");
    EXPECT_EQ(FindDriverNameConflict("dds", {"shm_extension", "dds_extension"}), "extension 'dds_extension'");
    EXPECT_EQ(FindDriverNameConflict("local", {"shm_extension"}), "the built-in local transport");
    EXPECT_EQ(FindDriverNameConflict("tcp", {"shm_extension", "net_extension"}), "extension 'net_extension'");
    EXPECT_EQ(FindDriverNameConflict("http", {"net_extension", "shm_extension"}), "extension 'net_extension'");
    EXPECT_EQ(FindDriverNameConflict("udp", {"shm_extension"}), "");
    EXPECT_EQ(FindDriverNameConflict("net", {"shm_extension", "net_extension"}), "");
    // Only the exact "<name>_extension" counts; shm_extension never conflicts with itself.
    EXPECT_EQ(FindDriverNameConflict("iceoryx", {"shm_extension", "iceoryx_extension2", "xiceoryx_extension"}), "");
    EXPECT_EQ(FindDriverNameConflict("shm", {"shm_extension"}), "");
}

// EXT-45 A publisher works under require_read_only on this kernel, and the
// selfdev health counters reach the initialization report.
TEST_F(ShmDriverTest, ReportsSelfdevHealthCounters)
{
    ShmBusOptions busOptions;
    busOptions.require_read_only = true;
    auto& d = Init(YAML::Node(), busOptions);
    const auto info = IntInfo(UniqueTopic());
    Received rx;
    ASSERT_TRUE(d.RegisterSendType(SendType(info)));
    ASSERT_TRUE(d.OnMessage(Handler(info, &rx)));
    StopGuard stop{this};
    d.Start();
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(StdUrl(info.topic_name, kIntType)); }));
    SendInt(info, 1);
    ASSERT_TRUE(WaitFor([&rx] { return rx.Ints() == 1; }));

    const auto stats = bus_->Stats();
    const auto report = d.GenInitializationReport();
    std::map<std::string, std::string> rows(report.begin(), report.end());
    EXPECT_EQ(rows["require read only"], "true");
    EXPECT_EQ(rows["quarantined"], std::to_string(stats.quarantined));
    EXPECT_EQ(rows["quarantined chunks"], std::to_string(stats.quarantined_chunks));
    EXPECT_EQ(rows["unverifiable peers"], std::to_string(stats.unverifiable_peers));
    EXPECT_EQ(rows["unsealed segments"], std::to_string(stats.unsealed_segments));
    EXPECT_EQ(rows["unknown messages"], std::to_string(stats.unknown_messages));
    EXPECT_EQ(rows["deferred sends"], std::to_string(stats.deferred_sends));
    EXPECT_EQ(rows["send queue overflows"], std::to_string(stats.send_queue_overflows));
    EXPECT_EQ(rows["connect retries"], std::to_string(stats.connect_retries));
    EXPECT_EQ(stats.unsealed_segments, 0u);
}

// EXT-46 Bus counters are the sum over the live publishers and subscriptions.
TEST_F(ShmDriverTest, BusStatsSumEveryEndpoint)
{
    auto& d = Init();
    const auto a = IntInfo(UniqueTopic("/a"));
    const auto b = IntInfo(UniqueTopic("/b"));
    ASSERT_TRUE(d.EnsurePodTopic(a.topic_name, kIntType, 8, 8));
    ASSERT_TRUE(d.EnsurePodTopic(b.topic_name, kIntType, 8, 8));
    PodValues rx;
    ASSERT_TRUE(d.RegisterPodSubscriber(a.topic_name, kIntType, RecordPod(&rx)));
    StopGuard stop{this};
    d.Start();
    ASSERT_TRUE(WaitFor([this, &a] { return HasSubscribers(PodUrl(a.topic_name, kIntType)); }));
    const auto stats = bus_->Stats();
    uint64_t expectedDeferred = 0;
    for (const auto& url : {PodUrl(a.topic_name, kIntType), PodUrl(b.topic_name, kIntType)}) {
        auto* pub = Publisher(url);
        ASSERT_NE(pub, nullptr);
        expectedDeferred += pub->Stats().deferred_sends;
    }
    EXPECT_GE(stats.deferred_sends, expectedDeferred);
    EXPECT_EQ(stats.quarantined, 0u);
}

// ============================================================ re-Initialize

// Initialize() of a shut down bus with a conflicting domain fails and leaves
// the bus shut down.
void ExpectConflictingInitializeFails(ShmBus& bus)
{
    ShmBusOptions conflicting;
    conflicting.domain = "another_domain";
    const auto error = InitializeError(bus, conflicting);
    EXPECT_NE(error.find("another_domain"), std::string::npos) << error;
    EXPECT_FALSE(bus.TryAcquireOperation());
}

// A driver of a bus generation that was shut down: its loans and sends are
// refused, and it cannot shut the new generation down.
void ExpectStaleDriverRefused(ShmTransportDriver& stale, const transport::TransportInfo& info, ShmPublisher* fresh)
{
    transport::LoanedSampleHandle h;
    EXPECT_FALSE(stale.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, h));
    IntMsg msg{3};
    auto ctx = PubContext();
    transport::MessageFrame frame{.info = info, .msg_ptr = &msg, .ctx_ref = ctx};
    stale.Send(frame);
    // Refused quietly like any send of a stopped driver: not a send failure,
    // and nothing reaches the new generation. Send() publishes synchronously,
    // so the new publisher's count is final when it returns.
    EXPECT_EQ(stale.SendFailures(), 0u);
    EXPECT_EQ(fresh->Stats().publishes, 1u);
    // Nor can it shut the new generation down.
    EXPECT_TRUE(stale.TryPrepareShutdown(1s));
    stale.Shutdown();
}

// EXT-47 A bus that was shut down starts again with the same location: all old
// state is gone, delivery is gated again, the old driver stays refused.
TEST_F(ShmDriverTest, BusReinitializesAfterShutdown)
{
    auto& first = Init();
    EXPECT_THROW(bus_->Initialize({}), std::runtime_error); // still live
    const auto info = IntInfo(UniqueTopic());
    Received rx1;
    ASSERT_TRUE(first.RegisterSendType(SendType(info)));
    ASSERT_TRUE(first.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    ASSERT_TRUE(first.OnMessage(Handler(info, &rx1)));
    first.Start();
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(StdUrl(info.topic_name, kIntType)); }));
    SendInt(info, 1);
    ASSERT_TRUE(WaitFor([&rx1] { return rx1.Ints() == 1; }));

    // The engine path: the extension shuts the bus down, the driver never hears.
    ASSERT_TRUE(bus_->TryPrepareShutdown(5s));
    ASSERT_TRUE(bus_->Shutdown());
    auto stale = std::move(driver_);

    // A failed attempt changes nothing: the bus stays shut down and can retry.
    ExpectConflictingInitializeFails(*bus_);

    bus_->Initialize({});
    EXPECT_THROW(bus_->Initialize({}), std::runtime_error);
    EXPECT_EQ(bus_->PublisherCount(), 0u);
    EXPECT_EQ(bus_->SubscriptionCount(), 0u);
    EXPECT_EQ(bus_->ListenerThreads(), 0u);

    driver_ = std::make_unique<ShmTransportDriver>(*bus_);
    driver_->Initialize(YAML::Node());
    Received rx2;
    ASSERT_TRUE(driver_->RegisterSendType(SendType(info)));
    ASSERT_TRUE(driver_->EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    ASSERT_TRUE(driver_->OnMessage(Handler(info, &rx2)));
    EXPECT_EQ(bus_->ListenerThreads(), 0u);
    StopGuard stop{this};
    driver_->Start();
    EXPECT_EQ(bus_->ListenerThreads(), 1u);
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(StdUrl(info.topic_name, kIntType)); }));
    SendInt(info, 2);
    ASSERT_TRUE(WaitFor([&rx2] { return rx2.Ints() == 1; }));
    EXPECT_EQ(rx2.Int(0), 2);
    EXPECT_EQ(rx1.Ints(), 1u);
    auto* fresh = Publisher(StdUrl(info.topic_name, kIntType));
    ASSERT_NE(fresh, nullptr);
    EXPECT_EQ(fresh->Stats().publishes, 1u);

    // The old driver's cached publishers are gone: refused, not dereferenced.
    ExpectStaleDriverRefused(*stale, info, fresh);
    EXPECT_TRUE(bus_->TryAcquireOperation());
    SendInt(info, 4);
    ASSERT_TRUE(WaitFor([&rx2] { return rx2.Ints() == 2; }));
    EXPECT_EQ(rx2.Int(1), 4);
    EXPECT_EQ(fresh->Stats().publishes, 2u);
}

// A POD and a ctx-meta loan whose publish the library refuses go back to
// their publishers; nothing is published.
void ExpectRefusedLoanPublishesRelease(ShmTransportDriver& d, const transport::TransportInfo& info,
                                       ShmPublisher* podPub, ShmPublisher* stdPub)
{
    transport::LoanedSampleHandle pod;
    ASSERT_TRUE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, pod));
    shm::test::FailAllocations(1);
    EXPECT_FALSE(d.TryPublishLoaned(pod));
    shm::test::FailAllocations(0);
    EXPECT_EQ(pod.driver_token, nullptr);
    EXPECT_EQ(podPub->Outstanding(), 0u);
    EXPECT_EQ(podPub->Stats().publishes, 0u);

    auto ctx = PubContext();
    transport::LoanedSampleHandle meta;
    ASSERT_TRUE(d.LoanSample(info, 4, transport::LoanMode::kCtxMetaThenPayload, ctx.get(), meta));
    std::copy_n("lost", 4, static_cast<char*>(meta.user_payload_ptr));
    shm::test::FailAllocations(1);
    EXPECT_FALSE(d.TryPublishLoaned(meta));
    shm::test::FailAllocations(0);
    EXPECT_EQ(stdPub->Outstanding(), 0u);
    EXPECT_EQ(stdPub->Stats().publishes, 0u);
}

// A Send() whose publish the library refuses logs the refusal once.
void ExpectRefusedSendLogged(ShmTransportDriver& d, transport::MessageFrame& frame)
{
    ScopedLogCounter log;
    shm::test::FailAllocations(1);
    d.Send(frame);
    shm::test::FailAllocations(0);
    EXPECT_EQ(log.Errors(), 1u);
    EXPECT_NE(log.Last().find("was refused"), std::string::npos) << log.Last();
}

// EXT-53 A publish the library refuses (out of memory while a subscriber is
// connected) gives the loan back: for a POD and a ctx-meta handle, and in
// Send(), which also counts the failure. Nothing is published, every slot
// stays usable and shutdown prepares at once.
TEST_F(ShmDriverTest, RefusedPublishReleasesLoan)
{
    auto& d = Init();
    const auto info = BlobInfo(UniqueTopic());
    Received rx;
    PodValues pods;
    ASSERT_TRUE(d.RegisterSendType(SendType(info)));
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kBlobType, 8, 8));
    ASSERT_TRUE(d.OnMessage(Handler(info, &rx)));
    ASSERT_TRUE(d.RegisterPodSubscriber(info.topic_name, kBlobType, RecordPod(&pods)));
    StopGuard stop{this};
    d.Start();
    const auto stdUrl = StdUrl(info.topic_name, kBlobType);
    const auto podUrl = PodUrl(info.topic_name, kBlobType);
    // The library only allocates in a publish when it has a subscriber.
    ASSERT_TRUE(WaitFor([this, &stdUrl, &podUrl] { return HasSubscribers(stdUrl) && HasSubscribers(podUrl); }));
    auto* stdPub = Publisher(stdUrl);
    auto* podPub = Publisher(podUrl);
    ASSERT_NE(stdPub, nullptr);
    ASSERT_NE(podPub, nullptr);

    ASSERT_NO_FATAL_FAILURE(ExpectRefusedLoanPublishesRelease(d, info, podPub, stdPub));
    auto ctx = PubContext();

    // Send() from a serialization cache allocates nothing of its own once warm,
    // so the injected failure hits the library's publish.
    BlobMsg msg{MakeBlob(100, 'r')};
    auto array = std::make_shared<ibmw::util::BufferArray>();
    ASSERT_TRUE(info.msg_type_support_ref.Serialize(kSerType, &msg, array->AllocatorNativeHandle(),
                                                    array->BufferArrayNativeHandle()));
    transport::MessageFrame frame{.info = info, .msg_ptr = nullptr, .ctx_ref = ctx};
    frame.serialization_cache.emplace(kSerType, std::shared_ptr<ibmw::util::BufferArrayView>(
                                                    new ibmw::util::BufferArrayView(*array),
                                                    [array](const ibmw::util::BufferArrayView* p) { delete p; }));
    d.Send(frame);
    ASSERT_TRUE(WaitFor([&rx] { return rx.Blobs() == 1; }));
    ExpectRefusedSendLogged(d, frame);
    EXPECT_EQ(d.SendFailures(), 1u);
    EXPECT_EQ(stdPub->Outstanding(), 0u);
    EXPECT_EQ(stdPub->Stats().publishes, 1u);

    d.Send(frame);
    ASSERT_TRUE(WaitFor([&rx] { return rx.Blobs() == 2; }));
    EXPECT_EQ(rx.Blob(1), msg.data);
    PublishPod(d, info, 7);
    ASSERT_TRUE(WaitFor([&pods] { return pods.count.load() == 1; }));
    EXPECT_EQ(pods.Snapshot().at(0), 7u);
    EXPECT_TRUE(d.TryPrepareShutdown(1s));
}

// EXT-54 A Start() that throws while attaching (out of memory) can be
// retried and the retry delivers; once a Start() succeeded, another throws.
TEST_F(ShmDriverTest, StartCanBeRetriedAfterFailure)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    Received rx;
    ASSERT_TRUE(d.RegisterSendType(SendType(info)));
    ASSERT_TRUE(d.OnMessage(Handler(info, &rx)));
    StopGuard stop{this};
    shm::test::FailAllocations(1);
    EXPECT_THROW(d.Start(), std::bad_alloc);
    shm::test::FailAllocations(0);
    EXPECT_EQ(bus_->ListenerThreads(), 0u);
    d.Start();
    EXPECT_EQ(bus_->ListenerThreads(), 1u);
    ASSERT_TRUE(WaitFor([this, &info] { return HasSubscribers(StdUrl(info.topic_name, kIntType)); }));
    SendInt(info, 7);
    ASSERT_TRUE(WaitFor([&rx] { return rx.Ints() == 1; }));
    EXPECT_EQ(rx.Int(0), 7);
    try {
        d.Start();
        ADD_FAILURE() << "a second Start() after a successful one must throw";
    } catch (const std::exception& e) {
        EXPECT_NE(std::string(e.what()).find("again after a Start() that threw"), std::string::npos) << e.what();
    }
    EXPECT_EQ(bus_->ListenerThreads(), 1u);
}

// EXT-55 Before Start() a POD loan looks its topic up while another thread
// registers POD topics: no data race (TSAN build) and every loan succeeds.
TEST_F(ShmDriverTest, PreStartPodLoanRacesPodTopicRegistration)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    std::atomic_bool done{false};
    size_t loans = 0;
    {
        JoiningThread registrar([&d, &info, &done] {
            for (int i = 0; i < 64; ++i) {
                EXPECT_TRUE(d.EnsurePodTopic(info.topic_name + "/" + std::to_string(i), kIntType, 8, 8));
            }
            done.store(true);
        });
        do {
            transport::LoanedSampleHandle h;
            if (!d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, h)) {
                break;
            }
            d.ReleaseLoaned(h);
            ++loans;
        } while (!done.load());
    }
    EXPECT_TRUE(done.load());
    EXPECT_GT(loans, 0u);
    transport::LoanedSampleHandle last;
    EXPECT_TRUE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, last));
    d.ReleaseLoaned(last);
    EXPECT_EQ(Publisher(PodUrl(info.topic_name, kIntType))->Outstanding(), 0u);
    EXPECT_EQ(bus_->PublisherCount(), 65u);
}

// EXT-56 A loan held across TryPrepareShutdown() makes it fail, and the
// holder can still publish or give back its handles while shutdown prepares;
// then preparation and Shutdown() succeed.
TEST_F(ShmDriverTest, LoansHeldAcrossPrepareCanStillBeReturned)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    ASSERT_TRUE(d.RegisterSendType(SendType(info)));
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    StopGuard stop{this};
    d.Start();
    auto* stdPub = Publisher(StdUrl(info.topic_name, kIntType));
    auto* podPub = Publisher(PodUrl(info.topic_name, kIntType));
    ASSERT_NE(stdPub, nullptr);
    ASSERT_NE(podPub, nullptr);

    auto ctx = PubContext();
    transport::LoanedSampleHandle meta;
    transport::LoanedSampleHandle pod;
    ASSERT_TRUE(d.LoanSample(info, sizeof(IntMsg), transport::LoanMode::kCtxMetaThenPayload, ctx.get(), meta));
    ASSERT_TRUE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, pod));
    const IntMsg msg{5};
    std::copy_n(reinterpret_cast<const char*>(&msg), sizeof(msg), static_cast<char*>(meta.user_payload_ptr));
    EXPECT_FALSE(d.TryPrepareShutdown(50ms));
    EXPECT_FALSE(d.TryPrepareShutdown(10ms)); // retryable
    transport::LoanedSampleHandle refused;
    EXPECT_FALSE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, refused));

    EXPECT_TRUE(d.TryPublishLoaned(meta));
    EXPECT_EQ(stdPub->Outstanding(), 0u);
    EXPECT_EQ(stdPub->Stats().publishes, 1u);
    EXPECT_FALSE(d.TryPrepareShutdown(10ms)); // the POD loan is still out
    d.ReleaseLoaned(pod);
    EXPECT_EQ(pod.driver_token, nullptr);
    EXPECT_EQ(podPub->Outstanding(), 0u);
    EXPECT_TRUE(d.TryPrepareShutdown(1s));
    d.Shutdown();
    EXPECT_EQ(bus_->PublisherCount(), 0u);
}

// EXT-57 After Shutdown() every loan fails cleanly, and copies of handles
// from before are refused without touching the freed publishers (ASAN build).
TEST_F(ShmDriverTest, LoansAfterShutdownFailCleanly)
{
    auto& d = Init();
    const auto info = IntInfo(UniqueTopic());
    constexpr std::string_view kRawType = "shm_ext_test/AfterShutdownRaw";
    ASSERT_TRUE(d.RegisterSendType(SendType(info)));
    ASSERT_TRUE(d.EnsurePodTopic(info.topic_name, kIntType, 8, 8));
    auto raw = CreateRawPodPublisher(&d, info.topic_name, kRawType, 64);
    auto ctxPub = CreateCtxMetaPublisher(&d, info.topic_name, kIntType);
    ASSERT_NE(raw, nullptr);
    ASSERT_NE(ctxPub, nullptr);
    d.Start();

    auto ctx = PubContext();
    transport::LoanedSampleHandle pod;
    transport::LoanedSampleHandle meta;
    ASSERT_TRUE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, pod));
    ASSERT_TRUE(d.LoanSample(info, sizeof(IntMsg), transport::LoanMode::kCtxMetaThenPayload, ctx.get(), meta));
    const auto podCopy = pod;
    const auto metaCopy = meta;
    d.ReleaseLoaned(pod);
    d.ReleaseLoaned(meta);
    d.Shutdown();
    ASSERT_EQ(bus_->PublisherCount(), 0u);

    transport::LoanedSampleHandle h;
    EXPECT_FALSE(d.LoanSample(info, 8, transport::LoanMode::kPodOnly, nullptr, h));
    EXPECT_FALSE(d.LoanSample(info, sizeof(IntMsg), transport::LoanMode::kCtxMetaThenPayload, ctx.get(), h));
    const IntMsg msg{1};
    EXPECT_FALSE(d.LoanSerializedSample(info, *ctx, &msg, h));
    EXPECT_EQ(h.driver_token, nullptr);
    EXPECT_FALSE(raw->borrow_loaned_sample(8).is_valid());
    EXPECT_FALSE(ctxPub->borrow_loaned_buffer(*ctx, 8).is_valid());

    auto s1 = podCopy;
    auto s2 = podCopy;
    auto s3 = metaCopy;
    auto s4 = metaCopy;
    EXPECT_FALSE(d.TryPublishLoaned(s1));
    d.ReleaseLoaned(s2);
    EXPECT_FALSE(d.TryPublishLoaned(s3));
    d.ReleaseLoaned(s4);
    EXPECT_EQ(s2.driver_token, nullptr);
    EXPECT_EQ(s4.driver_token, nullptr);
    SendInt(info, 2);
    EXPECT_EQ(d.SendFailures(), 0u); // refused quietly, like any send after shutdown
}

} // namespace
} // namespace ibmw::extensions::shm_extension
