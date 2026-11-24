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

#include "topology_common.h"
#include "uint8_multi_array_serializer.h"
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include "cpp/core.h"
#include "cpp/module_base.h"
#include "dds_ext/dds_transport_driver.h"
#include "dds_ext/ros2_type_helper.h"
#include "engine/engine.h"
#include "type_support/ros2/ros2_transport.h"
namespace {
using M = std_msgs::msg::UInt8MultiArray;
constexpr char RAW[] = "/mw_perf/topology/raw";
constexpr char DERIVED[] = "/mw_perf/topology/derived";
constexpr char TYPE[] = "std_msgs/msg/UInt8MultiArray";
ibmw::topology::Options g_options;
using ibmw::runtime::core::Engine;
Engine* g_engine = nullptr;
bool Touch(const char* path)
{
    if (!path || !*path) {
        return true;
    }
    std::ofstream f(path);
    return f.good();
}
bool WaitForStartGate()
{
    const char* gate = std::getenv("MW_PERF_START_GATE");
    if (!gate || !*gate) {
        return true;
    }
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < end) {
        std::ifstream f(gate);
        if (f.good()) {
            std::cerr << "DDS start gate opened: " << gate << "\n";
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::ifstream f(gate);
    std::cerr << "DDS start gate timeout: path=" << gate << " exists=" << (f.good() ? "true" : "false") << "\n";
    return false;
}
bool Wait(ibmw::extensions::dds_extension::DdsTransportDriver* d, const std::string& t, int expected)
{
    if (!d) {
        return false;
    }
    auto dt =
        ibmw::extensions::dds_extension::ROS2TypeHelper::ConvertToDdsTopicName(t, d->GetOptions().ros2_topic_prefix);
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    int final = 0;
    while (std::chrono::steady_clock::now() < end) {
        final = d->GetPublicationMatchedCount(dt);
        if (final >= expected) {
            std::cerr << "DDS publication match: topic=" << dt << " expected=" << expected << " final=" << final;
            std::cerr << "\n";
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    final = d->GetPublicationMatchedCount(dt);
    std::cerr << "DDS publication match timeout: topic=" << dt << " expected=" << expected << " final=" << final;
    std::cerr << "\n";
    return false;
}
class Source final : public ibmw::Module {
public:
    ibmw::ModuleDescriptor Info() const override { return {.module_name = "TopologyDdsSource"}; }
    bool Setup(ibmw::Runtime c) override
    {
        s_ = c.GetTransport().GetPublisher(RAW);
        return ibmw::ros2::transport::RegisterSendType<M>(s_, TYPE);
    }
    bool Run() override
    {
        run_ = true;
        th_ = std::thread([this] {
            if (!Wait(d_, RAW, 1)) {
                ok_ = false;
                g_engine->Shutdown();
                return;
            }
            const char* ready = std::getenv("MW_PERF_READY_FILE");
            if (ready && !Touch(ready)) {
                std::cerr << "DDS ready file create failed: " << ready << "\n";
                ok_ = false;
                g_engine->Shutdown();
                return;
            }
            if (!WaitForStartGate()) {
                ok_ = false;
                g_engine->Shutdown();
                return;
            }
            auto p = std::chrono::nanoseconds(1000000000ULL / g_options.hz);
            auto n = std::chrono::steady_clock::now();
            for (uint64_t i = 0; run_ && i < g_options.warmup + g_options.count; i++) {
                M m;
                ibmw::topology::Make(m, i, ibmw::common::util::MonotonicNs());
                ibmw::ros2::transport::Send(s_, TYPE, m);
                n += p;
                std::this_thread::sleep_until(n);
            }
            g_engine->Shutdown();
        });
        return true;
    }
    void Stop() override
    {
        run_ = false;
        if (th_.joinable()) {
            th_.join();
        }
    }
    bool Ok() const { return ok_; }

private:
    ibmw::transport::SenderRef s_;
    ibmw::extensions::dds_extension::DdsTransportDriver* d_{nullptr};
    std::atomic<bool> run_{false};
    std::atomic<bool> ok_{true};
    std::thread th_;
    IBMW_USE_DRIVER(ibmw::extensions::dds_extension::DdsTransportDriver, d_);
};
class Relay final : public ibmw::Module {
public:
    ibmw::ModuleDescriptor Info() const override { return {.module_name = "TopologyDdsRelay"}; }
    bool Setup(ibmw::Runtime c) override
    {
        s_ = c.GetTransport().GetPublisher(DERIVED);
        auto r = c.GetTransport().GetSubscriber(RAW);
        if (!ibmw::ros2::transport::RegisterSendType<M>(s_, TYPE)) {
            return false;
        }
        return ibmw::ros2::transport::OnMessage<M>(
            r, TYPE, [this](ibmw::transport::ContextRef, const std::shared_ptr<const M>& m) {
                uint64_t q;
                uint64_t t;
                uint64_t rn;
                if (ibmw::topology::Decode(*m, &q, &t, &rn)) {
                    auto x = *m;
                    rn = ibmw::common::util::MonotonicNs();
                    std::copy_n(reinterpret_cast<const uint8_t*>(&rn), ibmw::topology::FIELD_BYTES,
                                x.data.data() + ibmw::topology::RELAY_OFFSET);
                    ibmw::ros2::transport::Send(s_, TYPE, x);
                }
            });
    }
    bool Run() override
    {
        if (!Wait(d_, DERIVED, 2)) {
            return false;
        }
        const char* ready = std::getenv("MW_PERF_READY_FILE");
        return !ready || Touch(ready);
    }
    void Stop() override {}

private:
    ibmw::transport::SenderRef s_;
    ibmw::extensions::dds_extension::DdsTransportDriver* d_{nullptr};
    IBMW_USE_DRIVER(ibmw::extensions::dds_extension::DdsTransportDriver, d_);
};
class Sink final : public ibmw::Module {
public:
    Sink() : stats_("topology_dds_" + g_options.sinkId), seen_(g_options.count) { stats_.Reserve(g_options.count); }
    ibmw::ModuleDescriptor Info() const override { return {.module_name = "TopologyDdsSink"}; }
    bool Setup(ibmw::Runtime c) override
    {
        auto r = c.GetTransport().GetSubscriber(DERIVED);
        return ibmw::ros2::transport::OnMessage<M>(
            r, TYPE, [this](ibmw::transport::ContextRef, const std::shared_ptr<const M>& m) {
                uint64_t q;
                uint64_t t;
                uint64_t rn;
                auto now = ibmw::common::util::MonotonicNs();
                std::lock_guard l(mu_);
                if (!ibmw::topology::Decode(*m, &q, &t, &rn)) {
                    bad_++;
                    return;
                }
                if (!ibmw::topology::Valid(*m, now, &q, &t, &rn)) {
                    invalidTimestamp_++;
                    return;
                }
                if (q < g_options.warmup || q >= g_options.warmup + g_options.count) {
                    return;
                }
                received_++;
                if (have_ && q <= last_) {
                    outOfOrder_++;
                }
                last_ = q;
                have_ = true;
                auto i = q - g_options.warmup;
                if (seen_[i]) {
                    dup_++;
                    return;
                }
                seen_[i] = true;
                unique_++;
                stats_.Add(now - t);
                records_.push_back({q, t, rn, now});
                if (unique_ == g_options.count) {
                    g_engine->Shutdown();
                }
            });
    }
    bool Run() override { return true; }
    void Stop() override
    {
        std::lock_guard l(mu_);
        uint64_t pid = 0;
        uint64_t ticks = 0;
        try {
            if (auto x = getenv("MW_PERF_PRODUCER_PID")) {
                pid = std::stoull(x);
            }
            if (auto x = getenv("MW_PERF_PRODUCER_START_TIME_TICKS")) {
                ticks = std::stoull(x);
            }
        } catch (const std::exception& x) {
            // pid/ticks stay 0, so WriteArtifact fails and the run is reported invalid.
            std::cerr << "invalid MW_PERF_PRODUCER_* value: " << x.what() << "\n";
        }
        auto run = getenv("MW_PERF_RUN_ID");
        const bool complete = unique_ == g_options.count && received_ == g_options.count;
        bool valid = complete && !dup_ && !outOfOrder_ && !bad_ && !invalidTimestamp_;
        std::ofstream j;
        if (!g_options.jsonl.empty()) {
            j.open(g_options.jsonl);
        }
        bool a = g_options.jsonl.empty() || ibmw::topology::WriteArtifact(j, records_, run ? run : "", "DDS", "sink",
                                                                          g_options.sinkId, pid, ticks, DERIVED, valid);
        if (!g_options.status.empty()) {
            std::ofstream f(g_options.status);
            f << "{\"schema\":\"mw_perf.topology.status.v1\",\"received_measured\":" << received_;
            f << ",\"unique_measured\":" << unique_;
            f << ",\"missing\":" << g_options.count - std::min<uint64_t>(g_options.count, unique_);
            f << ",\"duplicate\":" << dup_ << ",\"out_of_order\":" << outOfOrder_ << ",\"invalid_payload\":" << bad_;
            f << ",\"invalid_timestamp\":" << invalidTimestamp_ << ",\"valid\":" << (valid && a ? "true" : "false");
            f << "}\n";
        }
        if (valid && a && !g_options.csv.empty()) {
            std::ofstream f(g_options.csv, std::ios::app);
            std::ifstream e(g_options.csv, std::ios::ate);
            if (!e || e.tellg() == 0) {
                f << ibmw::common::util::LatencyStats::kCsvHeader;
            }
            stats_.AppendCsvRow(f);
        }
    }

private:
    std::mutex mu_;
    uint64_t received_ = 0;
    uint64_t unique_ = 0;
    uint64_t dup_ = 0;
    uint64_t outOfOrder_ = 0;
    uint64_t bad_ = 0;
    uint64_t invalidTimestamp_ = 0;
    uint64_t last_ = 0;
    bool have_ = false;
    std::vector<bool> seen_;
    std::vector<ibmw::topology::Record> records_;
    ibmw::common::util::LatencyStats stats_;
};
// SIGINT/SIGTERM only write the signal number to a pipe (async-signal-safe);
// a watcher thread calls Engine::Shutdown(), which logs and locks.
std::mutex g_coreMutex;
int g_signalPipe[2] = {-1, -1};

// Makes `core` the target of SIGINT/SIGTERM while in scope.
class ScopedSignalCore {
public:
    explicit ScopedSignalCore(Engine* core) { Set(core); }
    ~ScopedSignalCore() { Set(nullptr); }
    ScopedSignalCore(const ScopedSignalCore&) = delete;
    ScopedSignalCore& operator=(const ScopedSignalCore&) = delete;

private:
    static void Set(Engine* core)
    {
        std::lock_guard<std::mutex> lck(g_coreMutex);
        g_engine = core;
    }
};

void SignalHandler(int sig)
{
    const int savedErrno = errno;
    const unsigned char byte = static_cast<unsigned char>(sig);
    [[maybe_unused]] auto ret = write(g_signalPipe[1], &byte, 1);
    errno = savedErrno;
}

bool InstallSignalHandlers()
{
    if (pipe2(g_signalPipe, O_CLOEXEC) != 0 || fcntl(g_signalPipe[1], F_SETFL, O_NONBLOCK) != 0) {
        return false;
    }
    std::thread([] {
        unsigned char sig = 0;
        while (true) {
            const ssize_t n = read(g_signalPipe[0], &sig, 1);
            if (n != 1) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                return;
            }
            std::lock_guard<std::mutex> lck(g_coreMutex);
            if (g_engine == nullptr) {
                // No engine (anymore): die from the signal, or exit if it cannot be re-raised.
                if (std::signal(sig, SIG_DFL) == SIG_ERR || raise(sig) != 0) {
                    std::_Exit(EXIT_FAILURE);
                }
                continue;
            }
            g_engine->Shutdown();
        }
    }).detach();
    return std::signal(SIGINT, SignalHandler) != SIG_ERR && std::signal(SIGTERM, SignalHandler) != SIG_ERR;
}
} // namespace
int main(int ac, char** av)
{
    if (!ibmw::topology::Parse(ac, av, g_options, true)) {
        return 2;
    }
    if (!InstallSignalHandlers()) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return 1;
    }
    try {
        ibmw::runtime::core::Engine e;
        ScopedSignalCore signalCore(&e);
        Source s;
        Relay r;
        Sink k;
        if (g_options.role == "source") {
            e.GetModuleBus().RegisterModule(s.NativeHandle());
        } else if (g_options.role == "relay") {
            e.GetModuleBus().RegisterModule(r.NativeHandle());
        } else {
            e.GetModuleBus().RegisterModule(k.NativeHandle());
        }
        ibmw::runtime::core::Engine::Options x;
        x.cfg_file_path = g_options.config;
        e.Initialize(x);
        e.Start();
        e.Shutdown();
        return g_options.role == "source" && !s.Ok();
    } catch (const std::exception& x) {
        std::cerr << x.what() << "\n";
        return 1;
    }
}
