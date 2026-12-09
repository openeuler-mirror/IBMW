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

#include "subscriber_module/subscriber_module.h"

#include <acl/acl.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dma_broker_ext/dma_broker_transport_driver.h"

namespace dma_broker_npu_passthrough_demo {
namespace dbx = ibmw::extensions::dma_broker_extension;
using Json = nlohmann::json;

namespace {
constexpr std::array<const char*, 3> TOPICS{"camera/q0/nchw", "camera/q1/nchw", "camera/q2/nchw"};
constexpr size_t QUEUE_COUNT = TOPICS.size();
constexpr char IMAGE_TYPE[] = "dma_broker_msgs/msg/NchwImage224";
constexpr size_t FRAME_ELEMENTS = 3 * 224 * 224;
constexpr size_t FRAME_BYTES = FRAME_ELEMENTS * sizeof(float);
constexpr size_t MAX_ERRORS = 32;
constexpr uint64_t MAX_GAP_LOGS = 4;

uint64_t SequenceGap(std::optional<uint64_t> previous, uint64_t sequence)
{
    if (!previous) {
        return 0;
    }
    if (sequence <= *previous) {
        throw std::runtime_error("duplicate or backwards frame sequence");
    }
    return sequence - *previous - 1;
}

struct NpuResources {
    aclrtContext context = nullptr;
    std::array<void*, QUEUE_COUNT> destinations{};
    bool initialized = false;
    bool cleanupAttempted = false;
    bool cleanupCompleted = false;

    template <typename ReportError>
    bool Close(ReportError report)
    {
        if (cleanupAttempted) {
            return cleanupCompleted;
        }
        cleanupAttempted = true;
        const auto check = [&report](aclError status, const std::string& operation) {
            if (status == ACL_SUCCESS) {
                return true;
            }
            report(operation + " failed: " + std::to_string(status));
            return false;
        };
        if (context) {
            if (!check(aclrtSetCurrentContext(context), "aclrtSetCurrentContext during cleanup")) {
                return false;
            }
            bool freed = true;
            for (size_t qid = 0; qid < QUEUE_COUNT; ++qid) {
                if (!destinations[qid]) {
                    continue;
                }
                if (check(aclrtFree(destinations[qid]), "aclrtFree(Q" + std::to_string(qid) + ")")) {
                    destinations[qid] = nullptr;
                } else {
                    freed = false;
                }
            }
            // Do not invalidate the context/ACL environment beneath a failed free.
            if (!freed || !check(aclrtDestroyContext(context), "aclrtDestroyContext")) {
                return false;
            }
            context = nullptr;
        }
        if (initialized) {
            if (!check(aclFinalize(), "aclFinalize")) {
                return false;
            }
            initialized = false;
        }
        cleanupCompleted = true;
        return true;
    }
};
} // namespace

struct SubscriberModule::Impl {
    struct Stream {
        std::atomic<uint64_t> count{0};
        std::atomic<uint64_t> gapEvents{0}, missingFrames{0};
        std::optional<uint64_t> sequence;
    };

    explicit Impl(ReceiverOptions value) : options(std::move(value)) {}
    ReceiverOptions options;
    dbx::DmaBrokerTransportDriver* driver = nullptr; // Owned by Engine.
    ibmw::logger::LoggerRef logger = ibmw::logger::GetSimpleLoggerRef();
    NpuResources npu;
    bool stopped = false;
    std::atomic<bool> unsafeCopy{false};
    std::array<Stream, QUEUE_COUNT> streams;
    std::vector<std::unique_ptr<ibmw::runtime::core::transport::LoanedSubscriptionHandle>> subscriptions;
    mutable std::mutex mutex;
    Json errors = Json::array();
    Json endpoints = Json::array();
    uint64_t errorCount = 0;

    void Error(size_t qid, const std::string& error)
    {
        bool recorded = false;
        {
            std::lock_guard lock(mutex);
            ++errorCount;
            if (errors.size() < MAX_ERRORS) {
                errors.push_back({{"qid", qid}, {"error", error}});
                recorded = true;
            }
        }
        if (recorded) {
            MW_LOG(logger, ibmw::common::util::kLogLevelError, "Q{}: {}", qid, error);
            std::cout << "THREE_ERROR " << qid << ' ' << error << std::endl;
        }
    }

    void OnFrame(size_t qid, dbx::DeviceFrameLease&& lease)
    {
        if (unsafeCopy.load()) {
            return;
        }
        auto& stream = streams[qid];
        const auto view = lease.View();
        try {
            if (aclrtSetCurrentContext(npu.context) != ACL_SUCCESS) {
                throw std::runtime_error("cannot bind NPU context");
            }
            if (view.memoryDomain != dbx::DeviceMemoryDomain::NPU_HBM || view.deviceId != options.deviceId ||
                view.bytes != FRAME_BYTES || !view.address) {
                throw std::runtime_error("HBM frame domain/device/size mismatch");
            }
            const uint64_t gap = SequenceGap(stream.sequence, view.sequence);
            if (npu.destinations[qid] == view.address) {
                throw std::runtime_error("source aliases destination");
            }
            if (aclrtMemcpy(npu.destinations[qid], FRAME_BYTES, view.address, FRAME_BYTES,
                            ACL_MEMCPY_DEVICE_TO_DEVICE) != ACL_SUCCESS) {
                lease.Retain();
                unsafeCopy.store(true);
                throw std::runtime_error("D2D completion unknown; source reference retained");
            }
            lease.Release();
            stream.sequence = view.sequence;
            if (gap) {
                stream.missingFrames.fetch_add(gap);
                if (stream.gapEvents.fetch_add(1) < MAX_GAP_LOGS) {
                    MW_LOG(logger, ibmw::common::util::kLogLevelWarn, "Q{} skipped {} frame(s), resumed at sequence {}",
                           qid, gap, view.sequence);
                }
            }
            if (stream.count.fetch_add(1) == 0) {
                std::cout << "FIRST_VALID_QUEUE " << qid << std::endl;
            }
        } catch (const std::exception& error) {
            Error(qid, error.what());
        }
    }

    void RecordEndpointStats(size_t qid, const dbx::DmaBrokerTransportDriver::EndpointStats& stat)
    {
        endpoints.push_back({{"topic", stat.topic},
                             {"delivered", stat.delivered},
                             {"released", stat.released},
                             {"outstanding", stat.outstanding}});
        if (stat.kind != "device_frame" || stat.delivered != streams[qid].count.load() ||
            stat.released != stat.delivered || stat.copied || stat.dropInvalid || stat.dropOutstandingLimit ||
            stat.dropNonContiguous || stat.takeErrors || stat.takeHeldLimit || stat.retained || stat.retainedHeld ||
            stat.outstanding) {
            Error(qid, "endpoint delivery/release/drop counters failed");
        }
    }

    void Finish()
    {
        if (stopped) {
            return;
        }
        // Transport shutdown has joined Driver dispatch before Module::Stop.
        const auto stats = driver->GetEndpointStats();
        if (stats.size() != QUEUE_COUNT) {
            Error(QUEUE_COUNT, "expected three device-frame endpoints");
        }
        for (size_t qid = 0; qid < QUEUE_COUNT; ++qid) {
            const auto* topic = TOPICS[qid];
            size_t matches = 0;
            for (const auto& stat : stats) {
                if (stat.topic != topic) {
                    continue;
                }
                ++matches;
                RecordEndpointStats(qid, stat);
            }
            if (matches != 1) {
                Error(qid, "missing or duplicate endpoint");
            }
        }
        for (auto& subscription : subscriptions) {
            if (!subscription->Close(std::chrono::seconds(5))) {
                Error(QUEUE_COUNT, "subscription close failed");
            }
        }
        subscriptions.clear();
        stopped = true;
    }
};

SubscriberModule::SubscriberModule(ReceiverOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}

SubscriberModule::~SubscriberModule()
{
    // Engine has already gone away; its cached logger must not be used here.
    impl_->logger = ibmw::logger::GetSimpleLoggerRef();
    try {
        if (!impl_->npu.cleanupAttempted) {
            if (impl_->unsafeCopy.load()) {
                impl_->Error(QUEUE_COUNT, "NPU resources retained: D2D completion unknown");
            } else {
                impl_->subscriptions.clear();
                impl_->npu.Close([this](const std::string& error) { impl_->Error(QUEUE_COUNT, error); });
            }
        }
    } catch (...) {
        std::cerr << "THREE_ERROR -1 NPU destructor cleanup failed; resources retained" << std::endl;
    }
    // Failed releases are not retried after the report or followed by ACL teardown.
    if (!impl_->npu.cleanupCompleted) {
        (void)impl_.release();
    }
}

ibmw::ModuleDescriptor SubscriberModule::Info() const
{
    return {.module_name = "FpgaSubscriberModule"};
}

bool SubscriberModule::Setup(ibmw::Runtime core)
{
    impl_->logger = core.GetLogger();
    MW_LOG(impl_->logger, ibmw::common::util::kLogLevelInfo, "FPGA SubscriberModule Setup");
    impl_->driver = dbx::DmaBrokerTransportDriver::Active();
    if (!impl_->driver) {
        throw std::runtime_error("Engine did not initialize dma_broker extension");
    }
    if (aclInit(nullptr) != ACL_SUCCESS) {
        throw std::runtime_error("aclInit failed");
    }
    impl_->npu.initialized = true;
    if (aclrtCreateContext(&impl_->npu.context, impl_->options.deviceId) != ACL_SUCCESS) {
        throw std::runtime_error("NPU context creation failed");
    }
    for (size_t qid = 0; qid < QUEUE_COUNT; ++qid) {
        if (aclrtMalloc(&impl_->npu.destinations[qid], FRAME_BYTES, ACL_MEM_MALLOC_HUGE_FIRST) != ACL_SUCCESS) {
            throw std::runtime_error("destination HBM allocation failed");
        }
        dbx::DeviceFrameOptions options;
        options.requiredDomain = dbx::DeviceFrameOptions::Domain::NPU_HBM;
        options.requiredDeviceId = impl_->options.deviceId;
        options.fieldBytes = FRAME_BYTES;
        options.maxOutstanding = 1;
        auto subscription = impl_->driver->AttachDeviceFrames(
            TOPICS[qid], IMAGE_TYPE, options,
            [this, qid](dbx::DeviceFrameLease&& lease) { impl_->OnFrame(qid, std::move(lease)); });
        if (!subscription) {
            throw std::runtime_error("HBM subscription failed for Q" + std::to_string(qid));
        }
        impl_->subscriptions.push_back(std::move(subscription));
    }
    std::cout << "FRAMEWORK_MODULE_SETUP_OK" << std::endl;
    return true;
}

bool SubscriberModule::Run()
{
    MW_LOG(impl_->logger, ibmw::common::util::kLogLevelInfo, "FPGA SubscriberModule Run");
    std::cout << "FRAMEWORK_MODULE_RUN_OK\nTHREE_SUBSCRIPTIONS_READY" << std::endl;
    return true;
}

void SubscriberModule::Stop()
{
    try {
        impl_->Finish();
        MW_LOG(impl_->logger, ibmw::common::util::kLogLevelInfo, "FPGA SubscriberModule Stop");
        std::cout << "FRAMEWORK_MODULE_STOP_OK" << std::endl;
    } catch (const std::exception& error) {
        impl_->Error(QUEUE_COUNT, error.what());
    }
    impl_->logger = ibmw::logger::GetSimpleLoggerRef();
}

bool SubscriberModule::HasErrors() const
{
    std::lock_guard lock(impl_->mutex);
    return impl_->errorCount != 0;
}

std::array<uint64_t, 3> SubscriberModule::Counts() const
{
    return {impl_->streams[0].count.load(), impl_->streams[1].count.load(), impl_->streams[2].count.load()};
}

bool SubscriberModule::ReleaseResources()
{
    impl_->logger = ibmw::logger::GetSimpleLoggerRef();
    if (impl_->npu.cleanupAttempted) {
        return impl_->npu.cleanupCompleted;
    }
    if (!impl_->stopped || !impl_->subscriptions.empty() || impl_->unsafeCopy.load()) {
        impl_->npu.cleanupAttempted = true;
        impl_->Error(QUEUE_COUNT, "NPU resources retained: receiver shutdown is not quiescent");
        return false;
    }
    return impl_->npu.Close([this](const std::string& error) { impl_->Error(QUEUE_COUNT, error); });
}

bool SubscriberModule::WriteSummary() const
{
    const bool passed = impl_->stopped && impl_->npu.cleanupCompleted && !HasErrors();
    Json gaps = Json::array(), missing = Json::array();
    for (const auto& stream : impl_->streams) {
        gaps.push_back(stream.gapEvents.load());
        missing.push_back(stream.missingFrames.load());
    }
    size_t remaining = 0;
    for (const auto* destination : impl_->npu.destinations) {
        remaining += destination != nullptr;
    }
    const Json report = {{"package", "dma_broker_npu_passthrough_demo"},
                         {"passed", passed},
                         {"counts", Counts()},
                         {"sequence_gaps", gaps},
                         {"missing_frames", missing},
                         {"errors", impl_->errors},
                         {"error_count", impl_->errorCount},
                         {"ibmw_endpoints", impl_->endpoints},
                         {"unsafe_copy_completion", impl_->unsafeCopy.load()},
                         {"cleanup",
                          {{"attempted", impl_->npu.cleanupAttempted},
                           {"completed", impl_->npu.cleanupCompleted},
                           {"remaining_buffers", remaining},
                           {"context_remaining", impl_->npu.context != nullptr}}}};
    std::ofstream output(SUMMARY_FILE);
    output << report.dump(2) << '\n';
    output.close();
    return output.good() && passed;
}

} // namespace dma_broker_npu_passthrough_demo
