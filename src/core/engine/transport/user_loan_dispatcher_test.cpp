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

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "engine/transport/transport_driver_dispatcher.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace ibmw::runtime::core::transport {
namespace {

constexpr size_t DRIVER_STORAGE_SIZE = 64;

class FakeUserLoanDriver : public TransportDriver {
public:
    enum class Result { kFailDirty, kWrongSource, kMinimalSuccess, kSuccess };

    FakeUserLoanDriver(std::string name, Result result) : name_(std::move(name)), result_(result) {}

    std::string_view Name() const noexcept override { return name_; }
    IBMW_DECLARE_DRIVER_SLOT("fake-user-loan")
    void Initialize(YAML::Node) override {}
    void Start() override {}
    void Shutdown() override {}
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return true; }
    bool OnMessage(const MessageHandlerWrapper&) noexcept override { return false; }
    void Send(MessageFrame&) noexcept override {}

    bool LoanSample(const TransportInfo&, size_t requestedSize, LoanMode mode, const ibmw::transport::Context*,
                    LoanedSampleHandle& out) noexcept override
    {
        ++loan_calls;
        saw_clean_input &= out.user_payload_ptr == nullptr && out.user_payload_size == 0 &&
                           out.driver_token == nullptr && out.source_driver == nullptr;
        out.user_payload_ptr = storage.data();
        if (result_ == Result::kMinimalSuccess) {
            out.source_driver = this;
            return true;
        }
        out.user_payload_size = requestedSize;
        out.mode = mode;
        out.driver_token = storage.data();
        if (result_ == Result::kFailDirty) {
            out.source_driver = this;
            return false;
        }
        out.source_driver = result_ == Result::kWrongSource ? wrong_source : this;
        return true;
    }

    void PublishLoaned(LoanedSampleHandle&) noexcept override { ++publish_calls; }
    void ReleaseLoaned(LoanedSampleHandle&) noexcept override { ++release_calls; }

    TransportDriver* wrong_source = nullptr;
    int loan_calls = 0;
    int publish_calls = 0;
    int release_calls = 0;
    bool saw_clean_input = true;

private:
    std::string name_;
    Result result_;
    std::array<std::byte, DRIVER_STORAGE_SIZE> storage{};
};

LoanAccessInfoWrapper LoanRequest()
{
    return LoanAccessInfoWrapper{.pkg_path = "pkg",
                                 .module_name = "module",
                                 .topic_name = "camera",
                                 .msg_type = ibmw_string_view_t{"Frame", 5},
                                 .requested_size = 32,
                                 .mode = LoanMode::kCtxMetaThenPayload};
}

SendTypeWrapper CameraSendType()
{
    SendTypeWrapper wrapper;
    wrapper.info.msg_type = "Frame";
    wrapper.info.topic_name = "camera";
    wrapper.info.pkg_path = "pkg";
    wrapper.info.module_name = "module";
    return wrapper;
}

// Initializes the dispatcher with the given drivers, in order, for every publisher topic.
void InitializeLoanDispatcher(TransportDriverDispatcher& dispatcher, TransportCatalog& catalog,
                              FrameworkAsyncTransportFilterBus& publishFilters,
                              const std::vector<FakeUserLoanDriver*>& drivers)
{
    std::vector<std::string> driverNames;
    for (auto* driver : drivers) {
        driverNames.emplace_back(driver->Name());
    }
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
    dispatcher.SetPubTopicsDriversRules({{".*", driverNames}});
    for (auto* driver : drivers) {
        dispatcher.RegisterTransportDriver(driver);
    }
    dispatcher.Initialize();
}

// A handle from a driver this dispatcher does not know is dropped without
// calling into that driver. Other side data stays driver-private.
void ExpectForeignHandlesDropped(TransportDriverDispatcher& dispatcher)
{
    FakeUserLoanDriver outsider("outsider", FakeUserLoanDriver::Result::kSuccess);
    LoanedSampleHandle forged;
    forged.source_driver = &outsider;
    dispatcher.PublishLoaned(forged);
    EXPECT_EQ(forged.source_driver, nullptr);
    EXPECT_EQ(outsider.publish_calls, 0);

    forged.source_driver = &outsider;
    dispatcher.ReleaseLoaned(forged);
    EXPECT_EQ(forged.source_driver, nullptr);
    EXPECT_EQ(outsider.release_calls, 0);
}

#ifdef IBMW_ENABLE_CORE_METRICS
// Parks the caller inside Controller::Register, which holds the controller
// mutex while it reads the driver name.
class NameBlockingDriver final : public FakeUserLoanDriver {
public:
    NameBlockingDriver() : FakeUserLoanDriver("name-blocking", Result::kSuccess) {}
    std::string_view Name() const noexcept override
    {
        std::call_once(entered_once, [this] { entered.set_value(); });
        released.wait();
        return "name-blocking";
    }
    mutable std::once_flag entered_once;
    mutable std::promise<void> entered;
    std::shared_future<void> released;
};

TEST(UserLoanDispatcher, LoanCompletionDoesNotTakeTheControllerMutex)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& metrics = observability::CoreMetricsController();
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FrameworkAsyncTransportFilterBus publishFilters;
    FakeUserLoanDriver good("good", FakeUserLoanDriver::Result::kSuccess);

    metrics.Initialize(&dispatcher);
    InitializeLoanDispatcher(dispatcher, catalog, publishFilters, {&good});
    ASSERT_TRUE(dispatcher.RegisterSendType(CameraSendType()));
    dispatcher.Start();
    auto publish = dispatcher.Loan(LoanRequest());
    auto releaseHandle = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(publish.source_driver, &good);
    ASSERT_EQ(releaseHandle.source_driver, &good);

    std::promise<void> release;
    NameBlockingDriver blocker;
    blocker.released = release.get_future().share();
    int otherDispatcher = 0;
    std::thread holder([&metrics, &otherDispatcher, &blocker] {
        (void)metrics.Register(&otherDispatcher, nullptr, "other-pkg", "other-module", "other", "Frame", {&blocker});
    });
    blocker.entered.get_future().wait();

    auto task = std::async(std::launch::async, [&dispatcher, &publish, &releaseHandle] {
        dispatcher.PublishLoaned(publish);
        dispatcher.ReleaseLoaned(releaseHandle);
    });
    const auto status = task.wait_for(std::chrono::seconds(10));
    release.set_value();
    holder.join();
    task.get();
    EXPECT_EQ(status, std::future_status::ready) << "Loan completion blocked on the controller mutex";
    EXPECT_EQ(good.publish_calls, 1);
    EXPECT_EQ(good.release_calls, 1);

    const auto json = metrics.registry().SnapshotJsonl();
    EXPECT_NE(json.find("\"loan_publish_called\":1"), std::string::npos);
    EXPECT_NE(json.find("\"loan_release_called\":1"), std::string::npos);
    dispatcher.Shutdown();
    EXPECT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
    unsetenv("IBMW_CORE_METRICS");
}
#endif

TEST(UserLoanDispatcher, IsolatesFailedAttemptsAndConsumesOnce)
{
#ifdef IBMW_ENABLE_CORE_METRICS
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& metrics = observability::CoreMetricsController();
#endif
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FrameworkAsyncTransportFilterBus publishFilters;
    FakeUserLoanDriver dirty("dirty", FakeUserLoanDriver::Result::kFailDirty);
    FakeUserLoanDriver good("good", FakeUserLoanDriver::Result::kSuccess);

#ifdef IBMW_ENABLE_CORE_METRICS
    metrics.Initialize(&dispatcher);
#endif
    InitializeLoanDispatcher(dispatcher, catalog, publishFilters, {&dirty, &good});

    ASSERT_TRUE(dispatcher.RegisterSendType(CameraSendType()));
#ifdef IBMW_ENABLE_CORE_METRICS
    metrics.Start(&dispatcher);
#endif
    dispatcher.Start();

    int tapCalls = 0;
    const auto tapHandle = dispatcher.RegisterPublishTap([&tapCalls](MessageFrame&) { ++tapCalls; });
    ASSERT_NE(tapHandle, 0U);

    auto publish = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(publish.source_driver, &good);
    EXPECT_TRUE(dirty.saw_clean_input);
    EXPECT_TRUE(good.saw_clean_input);
    EXPECT_EQ(dirty.loan_calls, 1);
    EXPECT_EQ(good.loan_calls, 1);
    dispatcher.PublishLoaned(publish);
    dispatcher.ReleaseLoaned(publish);
    EXPECT_EQ(good.publish_calls, 1);
    EXPECT_EQ(good.release_calls, 0);
    EXPECT_EQ(tapCalls, 0) << "The documented zero-copy fast path must bypass publish taps";

    auto release = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(release.source_driver, &good);
    dispatcher.ReleaseLoaned(release);
    dispatcher.PublishLoaned(release);
    EXPECT_EQ(good.publish_calls, 1);
    EXPECT_EQ(good.release_calls, 1);
    EXPECT_TRUE(dispatcher.UnregisterPublishTap(tapHandle));

    ExpectForeignHandlesDropped(dispatcher);

#ifdef IBMW_ENABLE_CORE_METRICS
    const auto json = metrics.registry().SnapshotJsonl();
    EXPECT_NE(json.find("\"loan_attempted\":2"), std::string::npos);
    EXPECT_NE(json.find("\"loan_succeeded\":2"), std::string::npos);
    EXPECT_NE(json.find("\"loan_publish_called\":1"), std::string::npos);
    EXPECT_NE(json.find("\"loan_release_called\":1"), std::string::npos);
    dispatcher.Shutdown();
    EXPECT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
    unsetenv("IBMW_CORE_METRICS");
#endif
}

TEST(UserLoanDispatcher, ReleaseAfterShutdownDropsHandleWithoutDriverCall)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FrameworkAsyncTransportFilterBus publishFilters;
    FakeUserLoanDriver good("good", FakeUserLoanDriver::Result::kSuccess);

    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
    dispatcher.SetPubTopicsDriversRules({{".*", {"good"}}});
    dispatcher.RegisterTransportDriver(&good);
    dispatcher.Initialize();

    SendTypeWrapper wrapper;
    wrapper.info.msg_type = "Frame";
    wrapper.info.topic_name = "camera";
    wrapper.info.pkg_path = "pkg";
    wrapper.info.module_name = "module";
    ASSERT_TRUE(dispatcher.RegisterSendType(std::move(wrapper)));
    dispatcher.Start();

    auto outstanding = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(outstanding.source_driver, &good);
    dispatcher.Shutdown();

    // After Shutdown the source driver may already be destroyed by its owner.
    dispatcher.ReleaseLoaned(outstanding);
    EXPECT_EQ(outstanding.source_driver, nullptr);
    EXPECT_EQ(outstanding.driver_token, nullptr);
    EXPECT_EQ(good.release_calls, 0);
}

TEST(UserLoanDispatcher, BooleanSuccessIsNotRejectedByMetricsSideInvariants)
{
#ifdef IBMW_ENABLE_CORE_METRICS
    unsetenv("IBMW_CORE_METRICS");
    auto& metrics = observability::CoreMetricsController();
    metrics.ResetForTesting();
#endif
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FrameworkAsyncTransportFilterBus publishFilters;
    FakeUserLoanDriver driver("minimal", FakeUserLoanDriver::Result::kMinimalSuccess);
#ifdef IBMW_ENABLE_CORE_METRICS
    metrics.Initialize(&dispatcher);
#endif
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
    dispatcher.SetPubTopicsDriversRules({{".*", {"minimal"}}});
    dispatcher.RegisterTransportDriver(&driver);
    dispatcher.Initialize();

    SendTypeWrapper wrapper;
    wrapper.info.msg_type = "Frame";
    wrapper.info.topic_name = "camera";
    wrapper.info.pkg_path = "pkg";
    wrapper.info.module_name = "module";
    ASSERT_TRUE(dispatcher.RegisterSendType(std::move(wrapper)));
    dispatcher.Start();

    auto handle = dispatcher.Loan(LoanRequest());
    EXPECT_EQ(handle.source_driver, &driver);
    EXPECT_NE(handle.user_payload_ptr, nullptr);
    EXPECT_EQ(handle.driver_token, nullptr);
    handle.user_payload_ptr = nullptr;
    dispatcher.PublishLoaned(handle);
    EXPECT_EQ(driver.publish_calls, 1);
    EXPECT_EQ(handle.source_driver, nullptr);

    handle = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(handle.source_driver, &driver);
    handle.user_payload_ptr = nullptr;
    dispatcher.ReleaseLoaned(handle);
    EXPECT_EQ(driver.release_calls, 1);
    EXPECT_EQ(handle.source_driver, nullptr);
#ifdef IBMW_ENABLE_CORE_METRICS
    EXPECT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
#endif
}

#ifdef IBMW_ENABLE_CORE_METRICS
TEST(UserLoanMetricsIntegration, RealDispatcherWorkloadWritesFinalSnapshot)
{
    const char* metricsMode = std::getenv("IBMW_CORE_METRICS");
    const char* outputDir = std::getenv("IBMW_OBSERVABILITY_OUTPUT_DIR");
    if (metricsMode == nullptr || std::string_view(metricsMode) != "counters" || outputDir == nullptr ||
        *outputDir == '\0') {
        GTEST_SKIP() << "Set IBMW_CORE_METRICS=counters and "
                        "IBMW_OBSERVABILITY_OUTPUT_DIR externally";
    }

    const auto metricsPath = std::filesystem::path(outputDir) / "metrics.jsonl";
    std::error_code removeError;
    std::filesystem::remove(metricsPath, removeError);

    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FrameworkAsyncTransportFilterBus publishFilters;
    FakeUserLoanDriver driver("metrics-user-loan", FakeUserLoanDriver::Result::kSuccess);
    auto& metrics = observability::CoreMetricsController();

    metrics.Initialize(&dispatcher);
    InitializeLoanDispatcher(dispatcher, catalog, publishFilters, {&driver});

    ASSERT_TRUE(dispatcher.RegisterSendType(CameraSendType()));

    metrics.Start(&dispatcher);
    dispatcher.Start();

    auto publish = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(publish.source_driver, &driver);
    dispatcher.PublishLoaned(publish);

    auto release = dispatcher.Loan(LoanRequest());
    ASSERT_EQ(release.source_driver, &driver);
    dispatcher.ReleaseLoaned(release);

    EXPECT_EQ(driver.loan_calls, 2);
    EXPECT_EQ(driver.publish_calls, 1);
    EXPECT_EQ(driver.release_calls, 1);

    ASSERT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
    std::ifstream input(metricsPath);
    ASSERT_TRUE(input.is_open()) << metricsPath;
    std::ostringstream contents;
    contents << input.rdbuf();
    const auto jsonl = contents.str();
    EXPECT_NE(jsonl.find("\"kind\":\"logical_loan\""), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_attempted\":2"), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_succeeded\":2"), std::string::npos);
    EXPECT_NE(jsonl.find("\"kind\":\"source_driver_loan\""), std::string::npos);
    EXPECT_NE(jsonl.find("\"driver\":\"metrics-user-loan\""), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_publish_called\":1"), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_release_called\":1"), std::string::npos);
}
#endif

} // namespace
} // namespace ibmw::runtime::core::transport
