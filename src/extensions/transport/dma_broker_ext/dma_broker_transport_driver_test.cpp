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

// Integration tests against a real dma-broker daemon (CPU general pools).
// The daemon binary path comes from IBMW_DMA_BROKER_DAEMON (set by CMake) or
// the DMA_BROKER_DAEMON environment variable; tests are skipped without it.

#include "dma_broker_ext/dma_broker_transport_driver.h"

#include <gtest/gtest.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <functional>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "c/util/type_support_base.h"
#include "cpp/transport/transport_context.h"

namespace ibmw::extensions::dma_broker_extension {
namespace {

using namespace std::chrono_literals;
namespace core_transport = runtime::core::transport;

struct Blob {
    std::vector<uint8_t> bytes;
};

const ibmw_type_support_base_t* BlobTypeSupport()
{
    static const ibmw_string_view_t serializations[] = {{"raw", 3}};
    static const ibmw_type_support_base_t support{
        .type_name = [](void*) { return ibmw_string_view_t{"ibmw.test/Blob", 14}; },
        .create = [](void*) -> void* { return new Blob; },
        .destroy = [](void*, void* value) { delete static_cast<Blob*>(value); },
        .copy = [](void*, const void* from, void* to) { *static_cast<Blob*>(to) = *static_cast<const Blob*>(from); },
        .move = [](void*, void* from, void* to) { *static_cast<Blob*>(to) = std::move(*static_cast<Blob*>(from)); },
        .serialize =
            [](void*, ibmw_string_view_t, const void* value, const ibmw_buffer_array_allocator_t* allocator,
               ibmw_buffer_array_t* buffers) {
                const auto& blob = *static_cast<const Blob*>(value);
                auto buffer = allocator->allocate(allocator->ctx, buffers, blob.bytes.size());
                if (buffer.data == nullptr || buffer.len < blob.bytes.size()) {
                    return false;
                }
                std::memcpy(buffer.data, blob.bytes.data(), blob.bytes.size());
                buffers->data[buffers->len - 1].len = blob.bytes.size();
                return true;
            },
        .deserialize =
            [](void*, ibmw_string_view_t, ibmw_buffer_array_view_t view, void* value) {
                auto& blob = *static_cast<Blob*>(value);
                blob.bytes.clear();
                for (size_t ii = 0; ii < view.len; ++ii) {
                    const auto* data = static_cast<const uint8_t*>(view.data[ii].data);
                    blob.bytes.insert(blob.bytes.end(), data, data + view.data[ii].len);
                }
                return true;
            },
        .serialization_types_supported_num = [](void*) { return size_t{1}; },
        .serialization_types_supported_list = [](void*) { return serializations; },
        .custom_type_support_ptr = [](void*) -> const void* { return nullptr; },
        .ctx = nullptr};
    return &support;
}

struct Pod {
    uint64_t sequence;
    uint32_t magic;
    uint32_t pad;
    uint8_t body[48];
};
constexpr uint32_t K_MAGIC = 0x44424D41U;

std::string DaemonPath()
{
    if (const char* env = std::getenv("DMA_BROKER_DAEMON")) {
        return env;
    }
#ifdef IBMW_DMA_BROKER_DAEMON
    return IBMW_DMA_BROKER_DAEMON;
#else
    return {};
#endif
}

class Broker {
public:
    bool Start()
    {
        const auto daemon = DaemonPath();
        if (daemon.empty() || ::access(daemon.c_str(), X_OK) != 0) {
            return false;
        }
        char tmpl[] = "/tmp/ibmw_dmabroker_XXXXXX";
        if (::mkdtemp(tmpl) == nullptr) {
            return false;
        }
        dir_ = tmpl;
        socket_ = dir_ + "/broker.sock";
        shm_ = "/ibmw_dmabroker_test_" + std::to_string(::getpid());
        config_ = dir_ + "/broker.toml";
        std::ofstream(config_)
            << "[broker]\n"
               "allow_larger_pool_fallback = false\n"
               "default_max_held_per_subscriber = 8\n"
               "[[pools]]\nname = \"g1k\"\nkind = \"general\"\nchunk_size = 1024\nchunk_count = 64\n"
               "[[pools]]\nname = \"g64k\"\nkind = \"general\"\nchunk_size = 65536\nchunk_count = 16\n";
        pid_ = ::fork();
        if (pid_ == 0) {
            const std::string log = dir_ + "/broker.log";
            std::freopen(log.c_str(), "w", stdout);
            std::freopen(log.c_str(), "a", stderr);
            ::execl(daemon.c_str(), daemon.c_str(), "--socket", socket_.c_str(), "--shm", shm_.c_str(), "--config",
                    config_.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        struct stat st {};
        for (int ii = 0; ii < 200; ++ii) {
            if (::stat(socket_.c_str(), &st) == 0) {
                std::this_thread::sleep_for(50ms);
                return true;
            }
            int status = 0;
            if (::waitpid(pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                return false;
            }
            std::this_thread::sleep_for(25ms);
        }
        return false;
    }

    void Stop()
    {
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            int status = 0;
            for (int ii = 0; ii < 100 && ::waitpid(pid_, &status, WNOHANG) == 0; ++ii) {
                std::this_thread::sleep_for(20ms);
            }
            if (::waitpid(pid_, &status, WNOHANG) == 0) {
                ::kill(pid_, SIGKILL);
                ::waitpid(pid_, &status, 0);
            }
            pid_ = -1;
        }
        // dma-broker does not unlink its segments on SIGTERM.
        if (!shm_.empty()) {
            ::shm_unlink(shm_.c_str());
            for (int ii = 0; ii < 8; ++ii) {
                ::shm_unlink((shm_ + ".payload." + std::to_string(ii)).c_str());
            }
            shm_.clear();
        }
        if (!dir_.empty()) {
            std::remove(socket_.c_str());
            std::remove(config_.c_str());
            std::remove((dir_ + "/broker.log").c_str());
            ::rmdir(dir_.c_str());
            dir_.clear();
        }
    }

    const std::string& Socket() const { return socket_; }

private:
    pid_t pid_ = -1;
    std::string dir_, socket_, shm_, config_;
};

Broker* g_broker = nullptr;

class BrokerEnvironment : public ::testing::Environment {
public:
    void SetUp() override
    {
        static Broker broker;
        if (broker.Start()) {
            g_broker = &broker;
        }
    }
    void TearDown() override
    {
        if (g_broker != nullptr) {
            g_broker->Stop();
        }
    }
};

const auto* const K_ENV = ::testing::AddGlobalTestEnvironment(new BrokerEnvironment);

YAML::Node DriverOptions(const std::string& name, const std::string& topicsYaml = "")
{
    YAML::Node node = topicsYaml.empty() ? YAML::Node(YAML::NodeType::Map) : YAML::Load(topicsYaml);
    node["socket_path"] = g_broker->Socket();
    node["runtime_name"] = name;
    node["wait_timeout_ms"] = 20;
    return node;
}

core_transport::TransportInfo Info(const std::string& topic, const std::string& type = "ibmw.test/Blob")
{
    return core_transport::TransportInfo{
        .msg_type = type, .topic_name = topic, .msg_type_support_ref = ibmw::util::TypeSupportRef(BlobTypeSupport())};
}

template <typename Pred>
bool WaitFor(std::mutex& mutex, std::condition_variable& cv, Pred pred, std::chrono::milliseconds timeout = 3s)
{
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, timeout, pred);
}

bool PublishPod(DmaBrokerTransportDriver& pub, const core_transport::TransportInfo& info, uint64_t sequence)
{
    core_transport::LoanedSampleHandle handle{};
    if (!pub.LoanSample(info, sizeof(Pod), core_transport::LoanMode::kPodOnly, nullptr, handle)) {
        return false;
    }
    auto* pod = static_cast<Pod*>(handle.user_payload_ptr);
    std::memset(pod, 0, sizeof(Pod));
    pod->sequence = sequence;
    pod->magic = K_MAGIC;
    for (size_t ii = 0; ii < sizeof(pod->body); ++ii) {
        pod->body[ii] = static_cast<uint8_t>(sequence + ii);
    }
    pub.PublishLoaned(handle);
    return handle.driver_token == nullptr;
}

std::optional<DmaBrokerTransportDriver::EndpointStats> FindStats(
    const std::vector<DmaBrokerTransportDriver::EndpointStats>& all, const std::string& kind)
{
    for (const auto& s : all) {
        if (s.kind == kind) {
            return s;
        }
    }
    return std::nullopt;
}

// Runs `body` in a forked child. Scenarios that deliberately keep chunks
// (Retain, leak-mode teardown) would otherwise drain the shared broker's
// pools across repeated runs; the broker reclaims them when the child exits.
void RunInChild(const std::function<void()>& body)
{
    std::fflush(nullptr);
    const pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        body();
        std::fflush(nullptr);
        ::_exit(::testing::Test::HasFailure() ? 1 : 0);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(pid, &status, 0), pid);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << "child scenario failed, see its output above";
}

class DmaBrokerDriverTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (g_broker != nullptr) {
            return;
        }
        const char* require = std::getenv("IBMW_DMA_BROKER_REQUIRE_DAEMON");
        if (require != nullptr && std::string(require) == "1") {
            FAIL() << "dma-broker daemon required but not available";
        }
        GTEST_SKIP() << "dma-broker daemon not available";
    }
};

void SendTypedSequence(DmaBrokerTransportDriver& pub, const core_transport::TransportInfo& info)
{
    for (int ii = 0; ii < 3; ++ii) {
        Blob blob;
        blob.bytes.assign(100 + ii * 3000, static_cast<uint8_t>(ii + 1)); // 2nd/3rd exceed the 1K pool
        auto ctx = std::make_shared<ibmw::transport::Context>();
        ctx->SetMetaValue("user-key", "v" + std::to_string(ii));
        core_transport::MessageFrame frame{.info = info, .msg_ptr = &blob, .ctx_ref = ctx};
        pub.Send(frame);
    }
}

void ExpectSerializedLoanDelivery(DmaBrokerTransportDriver& pub, const core_transport::TransportInfo& info,
                                  std::mutex& mutex, std::condition_variable& cv,
                                  const std::vector<std::pair<std::vector<uint8_t>, std::string>>& got)
{
    // LoanSerializedSample shares the typed wire format.
    Blob blob;
    blob.bytes.assign(64, 0x7E);
    ibmw::transport::Context ctx;
    ctx.SetMetaValue("user-key", "loaned");
    core_transport::LoanedSampleHandle handle{};
    ASSERT_TRUE(pub.LoanSerializedSample(info, ctx, &blob, handle));
    EXPECT_EQ(handle.user_payload_size, 64u);
    EXPECT_EQ(std::memcmp(handle.user_payload_ptr, blob.bytes.data(), 64), 0);
    pub.PublishLoaned(handle);
    ASSERT_TRUE(WaitFor(mutex, cv, [&got] { return got.size() == 4; }));
    EXPECT_EQ(got[3].first, blob.bytes);
    EXPECT_EQ(got[3].second, "loaned");
}

TEST_F(DmaBrokerDriverTest, TypedSendAndReceiveWithContextMeta)
{
    const std::string topic = "/ibmw/test/typed";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("typed_sub"));
    pub.Initialize(DriverOptions("typed_pub"));

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::pair<std::vector<uint8_t>, std::string>> got;
    std::string driverMeta, seqMeta;
    core_transport::MessageHandlerWrapper handler{.info = Info(topic)};
    handler.callback = [&mutex, &got, &driverMeta, &seqMeta, &cv](core_transport::MessageFrame& frame,
                                                                  std::function<void()>&&, const auto*) {
        std::lock_guard<std::mutex> lock(mutex);
        got.emplace_back(static_cast<const Blob*>(frame.msg_ptr)->bytes,
                         std::string(frame.ctx_ref.GetMetaValue("user-key")));
        driverMeta = std::string(frame.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER));
        seqMeta = std::string(frame.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ));
        cv.notify_all();
    };
    ASSERT_TRUE(sub.OnMessage(handler));
    ASSERT_TRUE(pub.RegisterSendType(core_transport::SendTypeWrapper{.info = Info(topic)}));
    sub.Start();
    pub.Start();

    const auto info = Info(topic);
    SendTypedSequence(pub, info);
    ASSERT_TRUE(WaitFor(mutex, cv, [&got] { return got.size() == 3; }));
    for (int ii = 0; ii < 3; ++ii) {
        EXPECT_EQ(got[ii].first, std::vector<uint8_t>(100 + ii * 3000, static_cast<uint8_t>(ii + 1)));
        EXPECT_EQ(got[ii].second, "v" + std::to_string(ii));
    }
    EXPECT_EQ(driverMeta, "dma_broker");
    EXPECT_FALSE(seqMeta.empty());

    ASSERT_NO_FATAL_FAILURE(ExpectSerializedLoanDelivery(pub, info, mutex, cv, got));

    pub.Shutdown();
    sub.Shutdown();
    const auto stats = sub.GetEndpointStats();
    ASSERT_EQ(stats.size(), 1u);
    EXPECT_EQ(stats[0].delivered, 4u);
    EXPECT_EQ(stats[0].copied, 0u);
    EXPECT_EQ(stats[0].dropInvalid, 0u);
}

void CancelUnpublishedPodLoan(DmaBrokerTransportDriver& pub, const core_transport::TransportInfo& info)
{
    // A cancelled loan never reaches the subscriber.
    core_transport::LoanedSampleHandle handle{};
    ASSERT_TRUE(pub.LoanSample(info, sizeof(Pod), core_transport::LoanMode::kPodOnly, nullptr, handle));
    pub.ReleaseLoaned(handle);
    EXPECT_EQ(handle.driver_token, nullptr);
}

TEST_F(DmaBrokerDriverTest, PodLoanToAttachLoanedIsZeroCopy)
{
    const std::string topic = "/ibmw/test/pod";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("pod_sub"));
    pub.Initialize(DriverOptions("pod_pub"));
    const auto info = Info(topic, "ibmw.test/Pod");

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<uint64_t> sequences;
    bool allValid = true;
    core_transport::LoanedMessageHandlerWrapper handler{.info = info};
    handler.callback = [&mutex, &allValid, &sequences, &cv](const ibmw_transport_context_base_t* ctx, const void* data,
                                                            size_t size, std::function<void()>&& release) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto* pod = static_cast<const Pod*>(data);
        allValid = allValid && ctx != nullptr && size == sizeof(Pod) && pod->magic == K_MAGIC &&
                   pod->body[5] == static_cast<uint8_t>(pod->sequence + 5);
        sequences.push_back(pod->sequence);
        release();
        release(); // idempotent
        cv.notify_all();
    };
    ASSERT_TRUE(sub.AttachLoaned(handler));
    ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
    sub.Start();
    pub.Start();

    for (uint64_t seq = 1; seq <= 20; ++seq) {
        ASSERT_TRUE(PublishPod(pub, info, seq));
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(WaitFor(mutex, cv, [&sequences] { return sequences.size() == 20; }));
    EXPECT_TRUE(allValid);
    for (uint64_t ii = 0; ii < 20; ++ii) {
        EXPECT_EQ(sequences[ii], ii + 1);
    }

    ASSERT_NO_FATAL_FAILURE(CancelUnpublishedPodLoan(pub, info));

    pub.Shutdown();
    sub.Shutdown();
    const auto stats = sub.GetEndpointStats();
    ASSERT_EQ(stats.size(), 1u);
    EXPECT_EQ(stats[0].zeroCopy, 20u);
    EXPECT_EQ(stats[0].released, 20u);
    EXPECT_EQ(stats[0].outstanding, 0u);
    const auto pstats = pub.GetPublisherStats();
    ASSERT_EQ(pstats.size(), 1u);
    EXPECT_EQ(pstats[0].published, 20u);
    EXPECT_EQ(pstats[0].cancelled, 1u);
}

void ExpectOnlyHeldPodDelivered(std::mutex& mutex, const size_t& callbacks, const Pod* const & heldPtr,
                                const uint64_t& heldSeq)
{
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(callbacks, 1u);              // frames 2..6 dropped while 1 is held
    EXPECT_EQ(heldPtr->sequence, heldSeq); // held payload still intact
}

void ReleaseOnAnotherThread(std::mutex& mutex, std::optional<std::function<void()>>& held)
{
    // TryPrepareShutdown stopped intake but kept resources; releasing from
    // another thread lets Close and Shutdown complete.
    std::function<void()> release;
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = std::move(*held);
    }
    std::thread([&release] { release(); }).join();
}

void ExpectRetainedDropCounters(DmaBrokerTransportDriver& sub)
{
    const auto stats = FindStats(sub.GetEndpointStats(), "retained");
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->delivered, 1u);
    EXPECT_EQ(stats->dropOutstandingLimit, 5u);
    EXPECT_EQ(stats->released, 1u);
    EXPECT_EQ(stats->maxOutstandingSeen, 1u);
}

TEST_F(DmaBrokerDriverTest, RetainedLoanDropsOverLimitAndRecoversCrossThread)
{
    const std::string topic = "/ibmw/test/retained";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("ret_sub"));
    pub.Initialize(DriverOptions("ret_pub"));
    const auto info = Info(topic, "ibmw.test/Pod");

    std::mutex mutex;
    std::condition_variable cv;
    std::optional<std::function<void()>> held;
    uint64_t heldSeq = 0;
    const Pod* heldPtr = nullptr;
    size_t callbacks = 0;
    core_transport::LoanedMessageHandlerWrapper handler{.info = info};
    handler.callback = [&mutex, &callbacks, &held, &heldPtr, &heldSeq, &cv](const ibmw_transport_context_base_t*,
                                                                            const void* data, size_t,
                                                                            std::function<void()>&& release) {
        std::lock_guard<std::mutex> lock(mutex);
        ++callbacks;
        if (!held) {
            held.emplace(std::move(release));
            heldPtr = static_cast<const Pod*>(data);
            heldSeq = heldPtr->sequence;
        } else {
            release();
        }
        cv.notify_all();
    };
    auto subscription = sub.AttachLoanedRetained(handler, core_transport::RetainedLoanOptions{1});
    ASSERT_NE(subscription, nullptr);
    ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
    sub.Start();
    pub.Start();

    ASSERT_TRUE(PublishPod(pub, info, 1));
    ASSERT_TRUE(WaitFor(mutex, cv, [&held] { return held.has_value(); }));
    for (uint64_t seq = 2; seq <= 6; ++seq) {
        ASSERT_TRUE(PublishPod(pub, info, seq));
    }
    std::this_thread::sleep_for(200ms);
    ExpectOnlyHeldPodDelivered(mutex, callbacks, heldPtr, heldSeq);
    EXPECT_FALSE(sub.TryPrepareShutdown(50ms)) << "must not quiesce while a lease is held";

    ReleaseOnAnotherThread(mutex, held);
    EXPECT_TRUE(subscription->Close(1s));
    pub.Shutdown();
    sub.Shutdown();
    ASSERT_NO_FATAL_FAILURE(ExpectRetainedDropCounters(sub));
    subscription.reset();
}

void ReleaseCallbacks(std::vector<std::function<void()>>& callbacks)
{
    for (auto& r : callbacks) {
        r();
    }
}

TEST_F(DmaBrokerDriverTest, RetainedLoanRecoversAfterRelease)
{
    const std::string topic = "/ibmw/test/retained_recover";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("rec_sub"));
    pub.Initialize(DriverOptions("rec_pub"));
    const auto info = Info(topic, "ibmw.test/Pod");

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::function<void()>> held;
    std::vector<uint64_t> seqs;
    core_transport::LoanedMessageHandlerWrapper handler{.info = info};
    handler.callback = [&mutex, &seqs, &held, &cv](const ibmw_transport_context_base_t*, const void* data, size_t,
                                                   std::function<void()>&& release) {
        std::lock_guard<std::mutex> lock(mutex);
        seqs.push_back(static_cast<const Pod*>(data)->sequence);
        held.push_back(std::move(release));
        cv.notify_all();
    };
    auto subscription = sub.AttachLoanedRetained(handler, core_transport::RetainedLoanOptions{2});
    ASSERT_NE(subscription, nullptr);
    ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
    sub.Start();
    pub.Start();

    for (uint64_t seq = 1; seq <= 4; ++seq) {
        ASSERT_TRUE(PublishPod(pub, info, seq));
    }
    ASSERT_TRUE(WaitFor(mutex, cv, [&seqs] { return seqs.size() == 2; }));
    std::this_thread::sleep_for(100ms);
    std::vector<std::function<void()>> toRelease;
    {
        std::lock_guard<std::mutex> lock(mutex);
        EXPECT_EQ(seqs.size(), 2u);
        toRelease.swap(held);
    }
    ReleaseCallbacks(toRelease);
    ASSERT_TRUE(PublishPod(pub, info, 5));
    ASSERT_TRUE(WaitFor(mutex, cv, [&seqs] { return seqs.size() == 3; }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        EXPECT_EQ(seqs.back(), 5u);
        toRelease.swap(held);
    }
    ReleaseCallbacks(toRelease);
    EXPECT_TRUE(subscription->Close(1s));
    pub.Shutdown();
    sub.Shutdown();
}

std::unique_ptr<core_transport::LoanedSubscriptionHandle> AttachCollectedDeviceFrames(
    DmaBrokerTransportDriver& sub, std::string_view topic, std::string_view msgType, const DeviceFrameOptions& options,
    std::mutex& mutex, std::vector<DeviceFrameLease>& leases, std::condition_variable& cv)
{
    return sub.AttachDeviceFrames(topic, msgType, options, [&mutex, &leases, &cv](DeviceFrameLease&& lease) {
        std::lock_guard<std::mutex> lock(mutex);
        leases.push_back(std::move(lease));
        cv.notify_all();
    });
}

void ExpectCpuFieldWindowAndRelease(DeviceFrameLease& lease)
{
    ASSERT_TRUE(lease.Valid());
    const auto& view = lease.View();
    EXPECT_EQ(view.memoryDomain, DeviceMemoryDomain::CPU_SHM);
    EXPECT_EQ(view.bytes, 16u);
    EXPECT_EQ(view.payloadSize, sizeof(Pod));
    EXPECT_GE(view.takeEndNs, view.takeBeginNs);
    // CPU pool: the address is host-readable, so the field content is checkable.
    EXPECT_EQ(static_cast<const uint8_t*>(view.address)[0], static_cast<uint8_t>(7));
    EXPECT_EQ(static_cast<const uint8_t*>(view.address)[15], static_cast<uint8_t>(7 + 15));

    // Release from a non-dispatch thread; second release is a no-op.
    std::thread([&lease] { lease.Release(); }).join();
    EXPECT_FALSE(lease.Valid());
    lease.Release();
}

TEST_F(DmaBrokerDriverTest, DeviceFramesOnCpuPoolExposeFieldWindow)
{
    RunInChild([] {
        const std::string topic = "/ibmw/test/device";
        DmaBrokerTransportDriver sub, pub;
        sub.Initialize(DriverOptions("dev_sub"));
        pub.Initialize(DriverOptions("dev_pub"));
        const auto info = Info(topic, "ibmw.test/Pod");

        DeviceFrameOptions options;
        options.fieldOffset = offsetof(Pod, body);
        options.fieldBytes = 16;
        options.maxOutstanding = 2;

        // Startup contract: the default requires an NPU HBM pool, a CPU pool fails.
        EXPECT_EQ(sub.AttachDeviceFrames(topic, info.msg_type, options, [](DeviceFrameLease&&) {}), nullptr);

        options.requiredDomain = DeviceFrameOptions::Domain::CPU_SHM;
        std::mutex mutex;
        std::condition_variable cv;
        std::vector<DeviceFrameLease> leases;
        auto subscription = AttachCollectedDeviceFrames(sub, topic, info.msg_type, options, mutex, leases, cv);
        ASSERT_NE(subscription, nullptr);
        ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
        sub.Start();
        pub.Start();

        ASSERT_TRUE(PublishPod(pub, info, 7));
        ASSERT_TRUE(WaitFor(mutex, cv, [&leases] { return leases.size() == 1; }));
        DeviceFrameLease lease;
        {
            std::lock_guard<std::mutex> lock(mutex);
            lease = std::move(leases[0]);
            leases.clear();
        }
        ASSERT_NO_FATAL_FAILURE(ExpectCpuFieldWindowAndRelease(lease));

        // Retain() detaches without returning the chunk.
        ASSERT_TRUE(PublishPod(pub, info, 8));
        ASSERT_TRUE(WaitFor(mutex, cv, [&leases] { return leases.size() == 1; }));
        {
            std::lock_guard<std::mutex> lock(mutex);
            leases[0].Retain();
            leases.clear();
        }
        EXPECT_TRUE(subscription->Close(1s));
        pub.Shutdown();
        sub.Shutdown();
        const auto stats = FindStats(sub.GetEndpointStats(), "device_frame");
        ASSERT_TRUE(stats.has_value());
        EXPECT_EQ(stats->delivered, 2u);
        EXPECT_EQ(stats->released, 1u);
        EXPECT_EQ(stats->retained, 1u);
        EXPECT_EQ(stats->outstanding, 0u);
    });
}

TEST_F(DmaBrokerDriverTest, StartupContractsFailLoudly)
{
    // memory_domain npu_hbm on a dynamic (CPU general pool) topic.
    DmaBrokerTransportDriver sub;
    sub.Initialize(DriverOptions("contract_sub", R"(
topics:
  - topic: /ibmw/test/hbm_only
    memory_domain: npu_hbm
  - topic: /ibmw/test/fixed
    payload_size: 32
)"));
    core_transport::LoanedMessageHandlerWrapper handler{.info = Info("/ibmw/test/hbm_only", "ibmw.test/Pod")};
    handler.callback = [](const auto*, const void*, size_t, std::function<void()>&&) {};
    EXPECT_FALSE(sub.AttachLoaned(handler));
    EXPECT_EQ(sub.AttachLoanedRetained(handler, core_transport::RetainedLoanOptions{1}), nullptr);
    EXPECT_TRUE(sub.GetEndpointStats().empty());

    // Retained bound must leave one broker held slot free.
    handler.info = Info("/ibmw/test/fixed", "ibmw.test/Pod");
    EXPECT_EQ(sub.AttachLoanedRetained(handler, core_transport::RetainedLoanOptions{8}), nullptr);
    EXPECT_EQ(sub.AttachLoanedRetained(handler, core_transport::RetainedLoanOptions{0}), nullptr);

    // payload_size contract vs. POD registration size.
    DmaBrokerTransportDriver pub;
    pub.Initialize(DriverOptions("contract_pub", R"(
topics:
  - topic: /ibmw/test/fixed
    payload_size: 32
  - topic: /ibmw/test/raw_typed
    framing: raw
)"));
    EXPECT_FALSE(pub.RegisterLoanedPodTopic(Info("/ibmw/test/fixed", "ibmw.test/Pod"), sizeof(Pod), alignof(Pod)));
    EXPECT_TRUE(pub.RegisterLoanedPodTopic(Info("/ibmw/test/fixed", "ibmw.test/Pod"), 32, 8));
    // Same topic cannot also be used for typed (ibmw-framed) publishing.
    EXPECT_FALSE(
        pub.RegisterSendType(core_transport::SendTypeWrapper{.info = Info("/ibmw/test/fixed", "ibmw.test/Pod")}));
    // raw framing + typed Send is rejected.
    EXPECT_FALSE(pub.RegisterSendType(core_transport::SendTypeWrapper{.info = Info("/ibmw/test/raw_typed")}));
    pub.Start();
    core_transport::LoanedSampleHandle handle{};
    EXPECT_FALSE(pub.LoanSample(Info("/ibmw/test/fixed", "ibmw.test/Pod"), 16, core_transport::LoanMode::kPodOnly,
                                nullptr, handle));
    pub.Shutdown();
    sub.Start();
    sub.Shutdown();
}

TEST_F(DmaBrokerDriverTest, InitializeRejectsBadConfig)
{
    {
        DmaBrokerTransportDriver driver;
        auto options = DriverOptions("bad_key");
        options["no_such_option"] = 1;
        EXPECT_ANY_THROW(driver.Initialize(options));
    }
    {
        DmaBrokerTransportDriver driver;
        auto options = DriverOptions("bad_socket");
        options["socket_path"] = "/tmp/ibmw_dmabroker_no_such.sock";
        EXPECT_ANY_THROW(driver.Initialize(options)); // no silent fallback
    }
    {
        DmaBrokerTransportDriver driver;
        auto options = DriverOptions("bad_domain", "topics:\n  - topic: /x\n    memory_domain: gpu\n");
        EXPECT_ANY_THROW(driver.Initialize(options));
    }
}

TEST_F(DmaBrokerDriverTest, ShutdownWaitsForLeasesAndLateLeaseOutlivesDriver)
{
    RunInChild([] {
        const std::string topic = "/ibmw/test/shutdown";
        DmaBrokerTransportDriver pub;
        pub.Initialize(DriverOptions("sd_pub"));
        const auto info = Info(topic, "ibmw.test/Pod");
        DeviceFrameLease lateLease;
        std::unique_ptr<core_transport::LoanedSubscriptionHandle> lateSubscription;
        {
            DmaBrokerTransportDriver sub;
            sub.Initialize(DriverOptions("sd_sub"));
            std::mutex mutex;
            std::condition_variable cv;
            std::vector<DeviceFrameLease> held;
            DeviceFrameOptions options;
            options.requiredDomain = DeviceFrameOptions::Domain::ANY;
            options.maxOutstanding = 2;
            auto subscription = AttachCollectedDeviceFrames(sub, topic, info.msg_type, options, mutex, held, cv);
            ASSERT_NE(subscription, nullptr);
            ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
            sub.Start();
            pub.Start();
            ASSERT_TRUE(PublishPod(pub, info, 1));
            ASSERT_TRUE(PublishPod(pub, info, 2));
            ASSERT_TRUE(WaitFor(mutex, cv, [&held] { return held.size() == 2; }));

            // Shutdown with leases held: refuses and keeps resources (retryable).
            sub.Shutdown();
            EXPECT_FALSE(subscription->Close(10ms));
            ASSERT_TRUE(held[0].Valid());
            EXPECT_EQ(static_cast<const Pod*>(held[0].View().address)->sequence, 1u); // CPU pool, still mapped
            held[0].Release();
            sub.Shutdown(); // still one lease outstanding
            EXPECT_FALSE(subscription->Close(10ms));

            // Keep the second lease and the handle beyond the driver's lifetime; the
            // destructor leaks the broker objects instead of unmapping the chunk.
            lateLease = std::move(held[1]);
            held.clear();
            lateSubscription = std::move(subscription);
        }
        ASSERT_TRUE(lateLease.Valid());
        EXPECT_EQ(static_cast<const Pod*>(lateLease.View().address)->sequence, 2u); // still mapped
        EXPECT_FALSE(lateSubscription->Close(10ms));                                // handle outlives the driver
        lateLease.Release();
        EXPECT_FALSE(lateLease.Valid());
        EXPECT_TRUE(lateSubscription->Close(10ms));
        lateSubscription.reset();
        pub.Shutdown();
    });
}

TEST_F(DmaBrokerDriverTest, RetainedDeviceFramesKeepOccupyingHeldSlots)
{
    RunInChild([] {
        const std::string topic = "/ibmw/test/device_retain";
        DmaBrokerTransportDriver sub, pub;
        sub.Initialize(DriverOptions("dret_sub")); // broker_max_held 8 -> 7 usable slots
        pub.Initialize(DriverOptions("dret_pub"));
        const auto info = Info(topic, "ibmw.test/Pod");

        DeviceFrameOptions options;
        options.requiredDomain = DeviceFrameOptions::Domain::CPU_SHM;
        options.maxOutstanding = 2;
        std::mutex mutex;
        std::condition_variable cv;
        size_t callbacks = 0;
        auto subscription =
            sub.AttachDeviceFrames(topic, info.msg_type, options, [&mutex, &callbacks, &cv](DeviceFrameLease&& lease) {
                lease.Retain(); // e.g. unfenced async device copy
                std::lock_guard<std::mutex> lock(mutex);
                ++callbacks;
                cv.notify_all();
            });
        ASSERT_NE(subscription, nullptr);
        ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
        sub.Start();
        pub.Start();

        for (uint64_t seq = 1; seq <= 7; ++seq) {
            ASSERT_TRUE(PublishPod(pub, info, seq));
            ASSERT_TRUE(WaitFor(mutex, cv, [&callbacks, &seq] { return callbacks == seq; }));
        }
        // All usable held slots are retained: further frames are taken and dropped
        // instead of stalling on the broker limit.
        for (uint64_t seq = 8; seq <= 10; ++seq) {
            ASSERT_TRUE(PublishPod(pub, info, seq));
        }
        std::this_thread::sleep_for(200ms);
        {
            std::lock_guard<std::mutex> lock(mutex);
            EXPECT_EQ(callbacks, 7u);
        }
        const auto stats = FindStats(sub.GetEndpointStats(), "device_frame");
        ASSERT_TRUE(stats.has_value());
        EXPECT_EQ(stats->retained, 7u);
        EXPECT_EQ(stats->retainedHeld, 7u);
        EXPECT_EQ(stats->outstanding, 0u);
        EXPECT_EQ(stats->dropOutstandingLimit, 3u);
        EXPECT_EQ(stats->takeHeldLimit, 0u);

        // Retained chunks do not block shutdown; the broker objects are leaked
        // until process exit so the chunks stay valid for the device.
        EXPECT_TRUE(subscription->Close(1s));
        pub.Shutdown();
        sub.Shutdown();
    });
}

TEST_F(DmaBrokerDriverTest, OversizedTypedSendFailsWithoutBreakingTopic)
{
    const std::string topic = "/ibmw/test/oversized";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("big_sub"));
    pub.Initialize(DriverOptions("big_pub"));
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<size_t> sizes;
    core_transport::MessageHandlerWrapper handler{.info = Info(topic)};
    handler.callback = [&mutex, &sizes, &cv](core_transport::MessageFrame& frame, std::function<void()>&&,
                                             const auto*) {
        std::lock_guard<std::mutex> lock(mutex);
        sizes.push_back(static_cast<const Blob*>(frame.msg_ptr)->bytes.size());
        cv.notify_all();
    };
    ASSERT_TRUE(sub.OnMessage(handler));
    ASSERT_TRUE(pub.RegisterSendType(core_transport::SendTypeWrapper{.info = Info(topic)}));
    sub.Start();
    pub.Start();

    const auto info = Info(topic);
    auto send = [&info, &pub](size_t bytes) {
        Blob blob;
        blob.bytes.assign(bytes, 0x5A);
        core_transport::MessageFrame frame{
            .info = info, .msg_ptr = &blob, .ctx_ref = std::make_shared<ibmw::transport::Context>()};
        pub.Send(frame);
    };
    send(70 * 1024); // larger than the biggest (64K) pool
    send(128);
    ASSERT_TRUE(WaitFor(mutex, cv, [&sizes] { return !sizes.empty(); }));
    std::this_thread::sleep_for(50ms);
    {
        std::lock_guard<std::mutex> lock(mutex);
        ASSERT_EQ(sizes.size(), 1u);
        EXPECT_EQ(sizes[0], 128u);
    }
    pub.Shutdown();
    sub.Shutdown();
    const auto pstats = pub.GetPublisherStats();
    ASSERT_EQ(pstats.size(), 1u);
    EXPECT_EQ(pstats[0].published, 1u);
}

TEST_F(DmaBrokerDriverTest, PrepareShutdownTimesOutWhileCallbackRuns)
{
    const std::string topic = "/ibmw/test/blocked";
    DmaBrokerTransportDriver sub, pub;
    sub.Initialize(DriverOptions("blk_sub"));
    pub.Initialize(DriverOptions("blk_pub"));
    const auto info = Info(topic, "ibmw.test/Pod");

    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool unblock = false;
    core_transport::LoanedMessageHandlerWrapper handler{.info = info};
    handler.callback = [&mutex, &entered, &cv, &unblock](const ibmw_transport_context_base_t*, const void*, size_t,
                                                         std::function<void()>&& release) {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&unblock] { return unblock; });
        release();
    };
    ASSERT_TRUE(sub.AttachLoaned(handler));
    ASSERT_TRUE(pub.RegisterLoanedPodTopic(info, sizeof(Pod), alignof(Pod)));
    sub.Start();
    pub.Start();
    ASSERT_TRUE(PublishPod(pub, info, 1));
    ASSERT_TRUE(WaitFor(mutex, cv, [&entered] { return entered; }));

    // The dispatch thread is stuck in user code: preparing times out (bounded)
    // instead of blocking on join, and stays retryable.
    const auto begin = std::chrono::steady_clock::now();
    EXPECT_FALSE(sub.TryPrepareShutdown(50ms));
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 1s);
    EXPECT_TRUE(sub.CanShutdownFromCurrentThread());

    {
        std::lock_guard<std::mutex> lock(mutex);
        unblock = true;
        cv.notify_all();
    }
    EXPECT_TRUE(sub.TryPrepareShutdown(1s));
    sub.Shutdown();
    pub.Shutdown();
    // Loans are refused once shutdown has started.
    core_transport::LoanedSampleHandle handle{};
    EXPECT_FALSE(pub.LoanSample(info, sizeof(Pod), core_transport::LoanMode::kPodOnly, nullptr, handle));
}

} // namespace
} // namespace ibmw::extensions::dma_broker_extension
