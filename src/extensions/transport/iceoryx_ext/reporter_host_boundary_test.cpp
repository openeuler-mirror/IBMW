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

#include "extension_api/ibmw_reporter_v1.h"

#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <array>
#include <atomic>
#include <thread>
#include <vector>
#include <gtest/gtest.h>

#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif
#ifdef IBMW_ENABLE_REPORTER_V1
#include "internal/reporter_sidecar.h"
#endif

namespace {
using Query = const ibmw_reporter_v1* (*)(void);

class ReporterHostBoundary : public ::testing::Test {
protected:
    void TearDown() override
    {
        unsetenv("IBMW_CORE_METRICS");
        unsetenv("IBMW_OBSERVABILITY_OUTPUT_DIR");
#ifdef IBMW_ENABLE_CORE_METRICS
        ibmw::runtime::core::observability::Controller::Instance().ResetForTesting();
#endif
    }
};

TEST_F(ReporterHostBoundary, DeepbindIceoryxResolvesTheHostOwner)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
#ifdef IBMW_ENABLE_CORE_METRICS
    ibmw::runtime::core::observability::Controller::Instance().Initialize();
#endif
#ifdef RTLD_DEEPBIND
    const int openFlags = RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND;
#else
    const int openFlags = RTLD_NOW | RTLD_LOCAL;
#endif
    void* plugin = dlopen(ICEORYX_EXTENSION_PATH, openFlags);
    ASSERT_NE(plugin, nullptr) << dlerror();
    auto pluginQuery = reinterpret_cast<Query>(dlsym(plugin, "ibmw_iceoryx_query_host_reporter_v1"));
    ASSERT_NE(pluginQuery, nullptr) << dlerror();
    void* host = dlopen(nullptr, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(host, nullptr);
    auto hostQuery = reinterpret_cast<Query>(dlsym(host, "ibmw_reporter_query_v1"));
    ASSERT_NE(hostQuery, nullptr);

    Dl_info owner{};
    ASSERT_NE(dladdr(reinterpret_cast<void*>(hostQuery), &owner), 0);
    ASSERT_NE(owner.dli_fname, nullptr);
    EXPECT_EQ(std::strstr(owner.dli_fname, "ibmw_iceoryx_transport"), nullptr);
#ifdef IBMW_ENABLE_REPORTER_V1
    const auto* api = pluginQuery();
    ASSERT_EQ(api, hostQuery());
    ASSERT_NE(api, nullptr);
    ibmw_reporter_slot_descriptor_v1 descriptor{};
    descriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.kind = {"fixture", 7};
    descriptor.metric = {"count", 5};
    auto* slot = api->register_slot(api->owner, &descriptor);
    ASSERT_NE(slot, nullptr);
    api->add(api->owner, slot, 1);
#else
    EXPECT_EQ(pluginQuery(), nullptr);
    EXPECT_EQ(hostQuery(), nullptr);
#endif
    dlclose(host);
    dlclose(plugin);
}

TEST_F(ReporterHostBoundary, RuntimeOffIsSafeNull)
{
#ifdef IBMW_ENABLE_CORE_METRICS
    ibmw::runtime::core::observability::Controller::Instance().Initialize();
#endif
    EXPECT_EQ(ibmw_reporter_query_v1(), nullptr);
    EXPECT_EQ(ibmw_reporter_query_batch_v1(), nullptr);
}

#if defined(IBMW_ENABLE_CORE_METRICS) && defined(IBMW_ENABLE_REPORTER_V1)
TEST_F(ReporterHostBoundary, QueryTracksControllerLifecycle)
{
    const auto dir = std::filesystem::temp_directory_path() / "ibmw_reporter_lifecycle_test";
    std::filesystem::remove_all(dir);
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    ASSERT_EQ(setenv("IBMW_OBSERVABILITY_OUTPUT_DIR", dir.c_str(), 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();

    EXPECT_EQ(ibmw_reporter_query_v1(), nullptr);
    controller.Initialize();
    EXPECT_NE(ibmw_reporter_query_v1(), nullptr);
    EXPECT_NE(ibmw_reporter_query_batch_v1(), nullptr);
    controller.Start();
    EXPECT_NE(ibmw_reporter_query_v1(), nullptr);
    EXPECT_TRUE(controller.FinalizeSnapshot());
    EXPECT_EQ(ibmw_reporter_query_v1(), nullptr);
    EXPECT_EQ(ibmw_reporter_query_batch_v1(), nullptr);

    unsetenv("IBMW_OBSERVABILITY_OUTPUT_DIR");
    std::filesystem::remove_all(dir);
}

TEST_F(ReporterHostBoundary, RetiredSlotsRemainSafeAndGenerationIsolated)
{
    const auto dir = std::filesystem::temp_directory_path() / "ibmw_reporter_stale_slot_test";
    std::filesystem::remove_all(dir);
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    ASSERT_EQ(setenv("IBMW_OBSERVABILITY_OUTPUT_DIR", dir.c_str(), 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();

    controller.Initialize();
    const auto* firstApi = ibmw_reporter_query_v1();
    ASSERT_NE(firstApi, nullptr);
    ibmw_reporter_slot_descriptor_v1 oldDescriptor{};
    oldDescriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    oldDescriptor.struct_size = sizeof(oldDescriptor);
    oldDescriptor.kind = {"retired_generation", 18};
    oldDescriptor.metric = {"old_count", 9};
    auto* oldSlot = firstApi->register_slot(firstApi->owner, &oldDescriptor);
    ASSERT_NE(oldSlot, nullptr);
    firstApi->add(firstApi->owner, oldSlot, 1);
    controller.Start();
    ASSERT_TRUE(controller.FinalizeSnapshot());

    // The V1 API has no unregister operation, so an extension may add late.
    constexpr uint64_t lateAddValue = 2;
    constexpr uint64_t retiredAddValue = 4;
    constexpr uint64_t newCountValue = 8;
    firstApi->add(firstApi->owner, oldSlot, lateAddValue);

    controller.Initialize();
    const auto* secondApi = ibmw_reporter_query_v1();
    ASSERT_NE(secondApi, nullptr);
    ibmw_reporter_slot_descriptor_v1 newDescriptor{};
    newDescriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    newDescriptor.struct_size = sizeof(newDescriptor);
    newDescriptor.kind = {"current_generation", 18};
    newDescriptor.metric = {"new_count", 9};
    auto* newSlot = secondApi->register_slot(secondApi->owner, &newDescriptor);
    ASSERT_NE(newSlot, nullptr);
    EXPECT_NE(newSlot, oldSlot);

    firstApi->add(firstApi->owner, oldSlot, retiredAddValue);
    secondApi->add(secondApi->owner, newSlot, newCountValue);
    const auto snapshot = controller.registry().ReporterSnapshotJsonl();
    EXPECT_EQ(snapshot.find("retired_generation"), std::string::npos);
    EXPECT_EQ(snapshot.find("old_count"), std::string::npos);
    EXPECT_NE(snapshot.find("current_generation"), std::string::npos);
    EXPECT_NE(snapshot.find("\"metric\":\"new_count\""), std::string::npos);
    EXPECT_NE(snapshot.find("\"value\":" + std::to_string(newCountValue)), std::string::npos);

    controller.Start();
    EXPECT_TRUE(controller.FinalizeSnapshot());
    std::filesystem::remove_all(dir);
}

// Number of times needle occurs in text.
size_t CountOccurrences(const std::string& text, std::string_view needle)
{
    size_t count = 0;
    for (size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; ++count, ++pos) {
    }
    return count;
}

void ExpectRetainedMetric(const std::string& snapshot, std::string_view metric, uint64_t value)
{
    const auto record = std::string("\"metric\":\"") + std::string(metric) +
                        "\",\"topic\":\"retained/topic\",\"type\":"
                        "\"RetainedType\",\"driver\":\"iceoryx\",\"value\":" +
                        std::to_string(value);
    EXPECT_NE(snapshot.find(record), std::string::npos) << metric;
}

constexpr size_t kLargeBatchSize = 9;

// Valid descriptors of kind, with metrics m0, m1, ...
std::vector<ibmw_reporter_slot_descriptor_v1> MakeBatchDescriptors(size_t count, const char* kind)
{
    static constexpr std::array<const char*, kLargeBatchSize> metrics{"m0", "m1", "m2", "m3", "m4",
                                                                      "m5", "m6", "m7", "m8"};
    std::vector<ibmw_reporter_slot_descriptor_v1> descriptors(count);
    for (size_t i = 0; i < count; ++i) {
        descriptors[i].abi_version = IBMW_REPORTER_ABI_VERSION_V1;
        descriptors[i].struct_size = sizeof(descriptors[i]);
        descriptors[i].kind = {kind, std::strlen(kind)};
        descriptors[i].metric = {metrics[i], 2};
    }
    return descriptors;
}

size_t CountKind(ibmw::runtime::core::observability::Controller& controller, std::string_view kind)
{
    return CountOccurrences(controller.registry().ReporterSnapshotJsonl(), "\"kind\":\"" + std::string(kind) + "\"");
}

TEST_F(ReporterHostBoundary, RetainedReceiveSnapshotsAllMetricsAndCallbackConservation)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* api = ibmw_reporter_query_v1();
    ASSERT_NE(api, nullptr);

    ibmw::extensions::iceoryx_extension::IoxReceiveReporter reporter;
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(batch, nullptr);
    ASSERT_TRUE(ibmw::extensions::iceoryx_extension::RegisterIoxReceiveReporterSlots(api, batch, reporter,
                                                                                     "retained/topic", "RetainedType"));

    constexpr uint64_t kEntered = 4;
    constexpr uint64_t kCompleted = 2;
    constexpr uint64_t kThrewStd = 1;
    constexpr uint64_t kThrewNonstd = 1;
    constexpr uint64_t delivered = 4;
    constexpr uint64_t released = 3;
    constexpr int64_t outstandingAdded = 2;
    constexpr uint64_t outstandingPeak = 2;
    api->add(api->owner, reporter.delivered, delivered);
    api->add(api->owner, reporter.callback_entered, kEntered);
    api->add(api->owner, reporter.callback_completed, kCompleted);
    api->add(api->owner, reporter.callback_threw_std, kThrewStd);
    api->add(api->owner, reporter.callback_threw_nonstd, kThrewNonstd);
    api->add(api->owner, reporter.released, released);
    api->add_signed(api->owner, reporter.outstanding, outstandingAdded);
    api->add_signed(api->owner, reporter.outstanding, -1);
    api->add(api->owner, reporter.outstanding_peak, outstandingPeak);
    api->add(api->owner, reporter.limit_drop, 1);

    const auto snapshot = controller.registry().ReporterSnapshotJsonl();
    const auto expectMetric = [&snapshot](std::string_view metric, uint64_t value) {
        ExpectRetainedMetric(snapshot, metric, value);
    };

    EXPECT_EQ(CountOccurrences(snapshot, "\"kind\":\"retained_iceoryx_receive\""), 9u);
    expectMetric("receive_delivered", delivered);
    expectMetric("callback_entered", kEntered);
    expectMetric("callback_completed", kCompleted);
    expectMetric("callback_threw_std", kThrewStd);
    expectMetric("callback_threw_nonstd", kThrewNonstd);
    expectMetric("receive_released", released);
    expectMetric("outstanding_current", 1);
    expectMetric("outstanding_peak", outstandingPeak);
    expectMetric("limit_drop", 1);
    EXPECT_EQ(kEntered, kCompleted + kThrewStd + kThrewNonstd);
}
#endif

#if defined(IBMW_ENABLE_CORE_METRICS) && defined(IBMW_ENABLE_REPORTER_V1)
TEST_F(ReporterHostBoundary, BatchVisibilityRollbackAndIndependence)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* v1 = ibmw_reporter_query_v1();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(v1, nullptr);
    ASSERT_NE(batch, nullptr);
    ASSERT_EQ(batch->owner, v1->owner);

    constexpr size_t smallBatchSize = 6;
    constexpr size_t largeBatchSize = kLargeBatchSize;
    const auto makeDescriptors = MakeBatchDescriptors;
    const auto countKind = [&controller](std::string_view kind) { return CountKind(controller, kind); };

    auto six = makeDescriptors(smallBatchSize, "batch_six");
    std::array<ibmw_reporter_slot_v1*, smallBatchSize> sixSlots{};
    ibmw_reporter_batch_transaction_v1* transaction = nullptr;
    ASSERT_TRUE(batch->prepare(batch->owner, six.data(), six.size(), sixSlots.data(), &transaction));
    EXPECT_EQ(countKind("batch_six"), 0u);
    batch->abort(batch->owner, transaction);
    EXPECT_EQ(countKind("batch_six"), 0u);

    for (size_t failAt = 0; failAt < six.size(); ++failAt) {
        auto invalid = six;
        invalid[failAt].metric = {nullptr, 0};
        transaction = nullptr;
        EXPECT_FALSE(batch->prepare(batch->owner, invalid.data(), invalid.size(), sixSlots.data(), &transaction));
        EXPECT_EQ(transaction, nullptr);
        EXPECT_EQ(countKind("batch_six"), 0u);
    }

    ASSERT_TRUE(batch->prepare(batch->owner, six.data(), six.size(), sixSlots.data(), &transaction));
    ASSERT_TRUE(batch->commit(batch->owner, transaction));
    EXPECT_EQ(countKind("batch_six"), smallBatchSize);

    auto nine = makeDescriptors(largeBatchSize, "batch_nine");
    std::array<ibmw_reporter_slot_v1*, largeBatchSize> nineSlots{};
    ASSERT_TRUE(batch->prepare(batch->owner, nine.data(), nine.size(), nineSlots.data(), &transaction));
    EXPECT_EQ(countKind("batch_nine"), 0u);
    ASSERT_TRUE(batch->commit(batch->owner, transaction));
    EXPECT_EQ(countKind("batch_nine"), largeBatchSize);

    auto first = sixSlots;
    ASSERT_TRUE(batch->prepare(batch->owner, six.data(), six.size(), sixSlots.data(), &transaction));
    ASSERT_TRUE(batch->commit(batch->owner, transaction));
    EXPECT_NE(first[0], sixSlots[0]);
    EXPECT_EQ(countKind("batch_six"), 12u);
}

TEST_F(ReporterHostBoundary, BatchOwnerMismatchAndOrdinaryV1FailClosed)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* v1 = ibmw_reporter_query_v1();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(v1, nullptr);
    ASSERT_NE(batch, nullptr);
    ibmw_reporter_slot_descriptor_v1 descriptor{};
    descriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.kind = {"ordinary", 8};
    descriptor.metric = {"count", 5};
    EXPECT_NE(v1->register_slot(v1->owner, &descriptor), v1->register_slot(v1->owner, &descriptor));

    auto invalid = *batch;
    invalid.owner = &invalid;
    ibmw_reporter_slot_v1* slot = nullptr;
    ibmw_reporter_batch_transaction_v1* transaction = nullptr;
    EXPECT_FALSE(invalid.prepare(invalid.owner, &descriptor, 1, &slot, &transaction));
    EXPECT_EQ(transaction, nullptr);
}

TEST_F(ReporterHostBoundary, BatchCommitAfterFreezeIsRejectedAndAbortIsSafe)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(batch, nullptr);
    ibmw_reporter_slot_descriptor_v1 descriptor{};
    descriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.kind = {"lifecycle", 9};
    descriptor.metric = {"count", 5};
    ibmw_reporter_slot_v1* slot = nullptr;
    ibmw_reporter_batch_transaction_v1* transaction = nullptr;
    ASSERT_TRUE(batch->prepare(batch->owner, &descriptor, 1, &slot, &transaction));
    ASSERT_NE(transaction, nullptr);
    controller.registry().Freeze();
    EXPECT_FALSE(batch->commit(batch->owner, transaction));
    batch->abort(batch->owner, transaction);
    EXPECT_EQ(controller.registry().ReporterSnapshotJsonl().find("lifecycle"), std::string::npos);
}

TEST_F(ReporterHostBoundary, InvalidTokenAndCommitAfterStartFailClosed)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(batch, nullptr);
    auto* invalid = reinterpret_cast<ibmw_reporter_batch_transaction_v1*>(static_cast<uintptr_t>(0x1234));
    EXPECT_FALSE(batch->commit(batch->owner, invalid));
    batch->abort(batch->owner, invalid);
    controller.Start();
    EXPECT_FALSE(batch->commit(batch->owner, invalid));
}

TEST_F(ReporterHostBoundary, ResetRetiresStagedSlotsAndInvalidatesToken)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* v1 = ibmw_reporter_query_v1();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(v1, nullptr);
    ASSERT_NE(batch, nullptr);
    ibmw_reporter_slot_descriptor_v1 descriptor{};
    descriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.kind = {"reset_staged", 12};
    descriptor.metric = {"count", 5};
    ibmw_reporter_slot_v1* slot = nullptr;
    ibmw_reporter_batch_transaction_v1* transaction = nullptr;
    ASSERT_TRUE(batch->prepare(batch->owner, &descriptor, 1, &slot, &transaction));
    controller.ResetForTesting();
    v1->add(v1->owner, slot, 1);
    EXPECT_FALSE(batch->commit(batch->owner, transaction));
    batch->abort(batch->owner, transaction);
}

TEST_F(ReporterHostBoundary, ConcurrentSnapshotSeesZeroOrWholeBatch)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& controller = ibmw::runtime::core::observability::Controller::Instance();
    controller.Initialize();
    const auto* batch = ibmw_reporter_query_batch_v1();
    ASSERT_NE(batch, nullptr);
    constexpr size_t kCount = 9;
    std::array<ibmw_reporter_slot_descriptor_v1, kCount> descriptors{};
    std::array<ibmw_reporter_slot_v1*, kCount> slots{};
    static constexpr std::array<const char*, kCount> metrics{"m0", "m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8"};
    for (size_t i = 0; i < kCount; ++i) {
        descriptors[i].abi_version = IBMW_REPORTER_ABI_VERSION_V1;
        descriptors[i].struct_size = sizeof(descriptors[i]);
        descriptors[i].kind = {"atomic_batch", 12};
        descriptors[i].metric = {metrics[i], 2};
    }
    ibmw_reporter_batch_transaction_v1* transaction = nullptr;
    ASSERT_TRUE(batch->prepare(batch->owner, descriptors.data(), kCount, slots.data(), &transaction));
    std::atomic_bool committed{false};
    std::thread commit([&batch, &transaction, &committed] {
        EXPECT_TRUE(batch->commit(batch->owner, transaction));
        committed.store(true, std::memory_order_release);
    });
    do {
        const auto snapshot = controller.registry().ReporterSnapshotJsonl();
        size_t count = 0;
        for (size_t pos = 0; (pos = snapshot.find("\"kind\":\"atomic_batch\"", pos)) != std::string::npos;
             ++count, ++pos) {
        }
        EXPECT_TRUE(count == 0 || count == kCount) << count;
    } while (!committed.load(std::memory_order_acquire));
    commit.join();
}
#endif
} // namespace
