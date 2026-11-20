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
#include <thread>
#include <unordered_set>

#include "cpp/transport/transport_handle.h"
#include "engine/transport/transport_access.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace ibmw::runtime::core::transport {
namespace {

constexpr size_t FRAME_SIZE = 128;
constexpr size_t FRAME_ALIGNMENT = 64;
constexpr size_t LOAN_SIZE = 32;
// Registration values that conflict with or are invalid for FRAME_SIZE/FRAME_ALIGNMENT.
constexpr size_t LARGER_FRAME_SIZE = 256;
constexpr size_t SMALLER_ALIGNMENT = 32;
constexpr size_t NON_POWER_OF_TWO_ALIGNMENT = 3;
constexpr size_t DRIVER_STORAGE_SIZE = 256;
// A second topic with its own (valid) frame layout, registered after the dispatcher started.
constexpr size_t OTHER_FRAME_SIZE = 64;
constexpr size_t OTHER_FRAME_ALIGNMENT = 64;

class FakePodDriver : public TransportDriver, public LoanedPodRegistrationCapabilityV1 {
public:
    std::string_view Name() const noexcept override { return "fake-pod"; }
    IBMW_DECLARE_DRIVER_SLOT("fake-pod")

    void Initialize(YAML::Node) override {}
    void Start() override {}
    void Shutdown() override {}
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return false; }
    bool OnMessage(const MessageHandlerWrapper&) noexcept override { return false; }
    void Send(MessageFrame&) noexcept override {}

    bool RegisterLoanedPodTopic(const TransportInfo& info, size_t sizeHint, size_t alignment) noexcept override
    {
        ++registration_calls;
        last_info = &info;
        last_size_hint = sizeHint;
        last_alignment = alignment;
        return supports_registration;
    }

    bool LoanSample(const TransportInfo& info, size_t requestedSize, LoanMode mode, const ibmw::transport::Context*,
                    LoanedSampleHandle& out) noexcept override
    {
        ++loan_calls;
        saw_clean_input &= out.user_payload_ptr == nullptr && out.user_payload_size == 0 &&
                           out.driver_token == nullptr && out.source_driver == nullptr;
        if (dirty_failure) {
            out.user_payload_ptr = storage.data();
            out.driver_token = storage.data();
            out.source_driver = this;
            return false;
        }
        EXPECT_EQ(&info, last_info);
        if (mode != LoanMode::kPodOnly || requestedSize > storage.size()) {
            return false;
        }
        out.user_payload_ptr = storage.data();
        out.user_payload_size = requestedSize;
        out.mode = mode;
        out.driver_token = storage.data();
        out.source_driver = forged_source ? forged_source : this;
        return true;
    }

    void PublishLoaned(LoanedSampleHandle& handle) noexcept override
    {
        ++publish_calls;
        handle = {};
    }

    void ReleaseLoaned(LoanedSampleHandle& handle) noexcept override
    {
        ++release_calls;
        handle = {};
    }

    bool supports_registration = true;
    bool dirty_failure = false;
    TransportDriver* forged_source = nullptr;
    bool saw_clean_input = true;
    int registration_calls = 0;
    int loan_calls = 0;
    int publish_calls = 0;
    int release_calls = 0;
    size_t last_size_hint = 0;
    size_t last_alignment = 0;
    const TransportInfo* last_info = nullptr;
    std::array<std::byte, DRIVER_STORAGE_SIZE> storage{};
};

// Initializes the dispatcher with the fake POD driver for every publisher topic.
void InitializePodDispatcher(TransportDriverDispatcher& dispatcher, TransportCatalog& catalog, FakePodDriver& driver)
{
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"fake-pod"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.loaned_pod_registration_v1 =
                                                   static_cast<LoanedPodRegistrationCapabilityV1*>(&driver)});
    dispatcher.Initialize();
}

class PodRegistrationTest : public ::testing::Test {
protected:
    void SetUp() override { InitializePodDispatcher(dispatcher, catalog, driver); }

    ibmw::transport::SenderRef Sender(std::string_view topic = "camera")
    {
        sender_access = std::make_unique<SenderAccess>("pkg", "module", topic, logger, dispatcher, passed_keys);
        return ibmw::transport::SenderRef(sender_access->NativeHandle());
    }

    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passed_keys;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FakePodDriver driver;
    std::unique_ptr<SenderAccess> sender_access;
};

TEST_F(PodRegistrationTest, PublicRegisterThenStartLoanPublishAndRelease)
{
    auto sender = Sender();
    ASSERT_TRUE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_TRUE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_EQ(driver.registration_calls, 1);
    EXPECT_EQ(driver.last_size_hint, FRAME_SIZE);
    EXPECT_EQ(driver.last_alignment, FRAME_ALIGNMENT);

    dispatcher.Start();
    auto publish = sender.Loan("Frame", 96);
    ASSERT_NE(publish.user_payload_ptr, nullptr);
    sender.PublishLoaned(publish);
    EXPECT_EQ(driver.publish_calls, 1);
    EXPECT_EQ(publish.source_driver, nullptr);

    auto release = sender.Loan("Frame", LOAN_SIZE);
    ASSERT_NE(release.user_payload_ptr, nullptr);
    sender.ReleaseLoaned(release);
    EXPECT_EQ(driver.release_calls, 1);
    EXPECT_EQ(release.source_driver, nullptr);
}

#ifdef IBMW_ENABLE_CORE_METRICS
TEST(PodMetricsIntegration, RealDispatcherWorkloadWritesFinalSnapshot)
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

    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passedKeys;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FakePodDriver driver;
    auto& metrics = observability::CoreMetricsController();

    metrics.Initialize(&dispatcher);
    InitializePodDispatcher(dispatcher, catalog, driver);

    SenderAccess access("metrics-pkg", "metrics-module", "metrics-camera", logger, dispatcher, passedKeys);
    ibmw::transport::SenderRef sender(access.NativeHandle());
    ASSERT_TRUE(sender.RegisterLoanedPodTopic("MetricsFrame", FRAME_SIZE, FRAME_ALIGNMENT));

    metrics.Start(&dispatcher);
    dispatcher.Start();

    auto loan = sender.Loan("MetricsFrame", 96);
    ASSERT_NE(loan.user_payload_ptr, nullptr);
    auto invalid = sender.Loan("MetricsFrame", driver.storage.size() + 1);
    EXPECT_EQ(invalid.user_payload_ptr, nullptr);

    sender.ReleaseLoaned(loan);
    sender.PublishLoaned(loan);
    EXPECT_EQ(driver.release_calls, 1);
    EXPECT_EQ(driver.publish_calls, 0);

    // Cached POD entries stay readable until the dispatcher drains its readers.
    EXPECT_FALSE(metrics.FinalizeSnapshot(&dispatcher));
    dispatcher.Shutdown();
    ASSERT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
    std::ifstream input(metricsPath);
    ASSERT_TRUE(input.is_open()) << metricsPath;
    std::ostringstream contents;
    contents << input.rdbuf();
    const auto jsonl = contents.str();
    EXPECT_NE(jsonl.find("\"kind\":\"logical_pod_loan\""), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_attempted\":2"), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_succeeded\":1"), std::string::npos);
    EXPECT_NE(jsonl.find("\"loan_failed\":1"), std::string::npos);
}

// Parks the caller inside Controller::RegisterPod, which holds the controller
// mutex while it reads the driver name.
class NameBlockingPodDriver final : public FakePodDriver {
public:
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

TEST(PodRegistrationMetrics, PodLoanDoesNotTakeTheControllerMutex)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passedKeys;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    FakePodDriver driver;
    auto& metrics = observability::CoreMetricsController();

    metrics.Initialize(&dispatcher);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"fake-pod"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.loaned_pod_registration_v1 =
                                                   static_cast<LoanedPodRegistrationCapabilityV1*>(&driver)});
    dispatcher.Initialize();
    SenderAccess access("metrics-pkg", "metrics-module", "metrics-camera", logger, dispatcher, passedKeys);
    ibmw::transport::SenderRef sender(access.NativeHandle());
    ASSERT_TRUE(sender.RegisterLoanedPodTopic("MetricsFrame", FRAME_SIZE, FRAME_ALIGNMENT));
    dispatcher.Start();

    std::promise<void> release;
    NameBlockingPodDriver blocker;
    blocker.released = release.get_future().share();
    int otherDispatcher = 0;
    int otherRegistration = 0;
    std::thread holder([&metrics, &otherDispatcher, &otherRegistration, &blocker] {
        (void)metrics.RegisterPod(&otherDispatcher, &otherRegistration, "other", "Frame", &blocker);
    });
    blocker.entered.get_future().wait();

    auto loanTask = std::async(std::launch::async, [&sender] {
        auto loan = sender.Loan("MetricsFrame", 96);
        const bool loaned = loan.user_payload_ptr != nullptr;
        if (loaned) {
            sender.ReleaseLoaned(loan);
        }
        return loaned;
    });
    const auto status = loanTask.wait_for(std::chrono::seconds(10));
    release.set_value();
    holder.join();
    EXPECT_EQ(status, std::future_status::ready) << "Loan blocked on the controller mutex";
    EXPECT_TRUE(loanTask.get());

    const auto json = metrics.registry().SnapshotJsonl();
    EXPECT_NE(json.find("\"loan_attempted\":1"), std::string::npos);
    EXPECT_NE(json.find("\"loan_succeeded\":1"), std::string::npos);
    dispatcher.Shutdown();
    EXPECT_TRUE(metrics.FinalizeSnapshot(&dispatcher));
    unsetenv("IBMW_CORE_METRICS");
}
#endif

TEST_F(PodRegistrationTest, RejectsInvalidConflictingAndLateRegistration)
{
    auto sender = Sender();
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", 0, FRAME_ALIGNMENT));
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, 0));
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, NON_POWER_OF_TWO_ALIGNMENT));
    if constexpr (sizeof(size_t) > sizeof(uint32_t)) {
        EXPECT_FALSE(sender.RegisterLoanedPodTopic(
            "Frame", static_cast<size_t>(std::numeric_limits<uint32_t>::max()) + 1, FRAME_ALIGNMENT));
    }
    EXPECT_TRUE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", LARGER_FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, SMALLER_ALIGNMENT));
    EXPECT_EQ(driver.registration_calls, 1);

    dispatcher.Start();
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Other", OTHER_FRAME_SIZE, OTHER_FRAME_ALIGNMENT));
}

class RoutedPodDriver final : public FakePodDriver {
public:
    RoutedPodDriver(std::string name, bool supportsPod) : name_(std::move(name))
    {
        supports_registration = supportsPod;
    }
    std::string_view Name() const noexcept override { return name_; }

private:
    std::string name_;
};

TEST(PodRegistrationRouting, SelectedPodDriverWinsOverNormalCatalog)
{
    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passedKeys;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    RoutedPodDriver first("normal-first", false);
    RoutedPodDriver selected("pod-selected", true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"normal-first", "pod-selected"}}});
    dispatcher.RegisterTransportDriver(&first);
    dispatcher.RegisterTransportDriver(
        &selected, TransportDriverCapabilitiesV1{.loaned_pod_registration_v1 =
                                                     static_cast<LoanedPodRegistrationCapabilityV1*>(&selected)});
    dispatcher.Initialize();

    auto normal = std::make_unique<SendTypeWrapper>();
    normal->info.msg_type = "Frame";
    normal->info.topic_name = "camera";
    normal->info.pkg_path = "pkg";
    normal->info.module_name = "module";
    normal->cached_drivers = {&first, &selected};
    ASSERT_TRUE(catalog.RegisterSendType(std::move(normal)));

    SenderAccess access("pkg", "module", "camera", logger, dispatcher, passedKeys);
    ibmw::transport::SenderRef sender(access.NativeHandle());
    ASSERT_TRUE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    dispatcher.Start();

    EXPECT_NE(sender.Loan("Frame", LOAN_SIZE).user_payload_ptr, nullptr);
    EXPECT_EQ(first.loan_calls, 0);
    EXPECT_EQ(selected.loan_calls, 1);
}

TEST_F(PodRegistrationTest, FailedDriverRegistrationDoesNotEnableLoan)
{
    driver.supports_registration = false;
    auto sender = Sender();
    EXPECT_FALSE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_EQ(driver.registration_calls, 1);

    dispatcher.Start();
    EXPECT_EQ(sender.Loan("Frame", LOAN_SIZE).user_payload_ptr, nullptr);
    EXPECT_EQ(driver.loan_calls, 0);
}

TEST_F(PodRegistrationTest, RejectsFalseResultButAcceptsSuccessfulDriverHandle)
{
    auto sender = Sender();
    ASSERT_TRUE(sender.RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    dispatcher.Start();

    driver.dirty_failure = true;
    EXPECT_EQ(sender.Loan("Frame", LOAN_SIZE).source_driver, nullptr);
    EXPECT_TRUE(driver.saw_clean_input);

    driver.dirty_failure = false;
    FakePodDriver outsider;
    driver.forged_source = &outsider;
    EXPECT_EQ(sender.Loan("Frame", LOAN_SIZE).source_driver, &outsider);
    EXPECT_EQ(driver.release_calls, 0);
}

TEST(PodRegistrationRouting, LegacyDriverWithoutCapabilityFailsClearly)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    RoutedPodDriver legacy("legacy", true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"legacy"}}});
    dispatcher.RegisterTransportDriver(&legacy);
    dispatcher.Initialize();

    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passedKeys;
    SenderAccess access("pkg", "module", "camera", logger, dispatcher, passedKeys);
    EXPECT_FALSE(
        ibmw::transport::SenderRef(access.NativeHandle()).RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_EQ(legacy.registration_calls, 0);
}

TEST(PodRegistrationRouting, CapabilityFailureDoesNotFallback)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    RoutedPodDriver rejecting("rejecting", false);
    RoutedPodDriver fallback("fallback", true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPubTopicsDriversRules({{".*", {"rejecting", "fallback"}}});
    dispatcher.RegisterTransportDriver(
        &rejecting, TransportDriverCapabilitiesV1{.loaned_pod_registration_v1 =
                                                      static_cast<LoanedPodRegistrationCapabilityV1*>(&rejecting)});
    dispatcher.RegisterTransportDriver(
        &fallback, TransportDriverCapabilitiesV1{.loaned_pod_registration_v1 =
                                                     static_cast<LoanedPodRegistrationCapabilityV1*>(&fallback)});
    dispatcher.Initialize();

    ibmw::common::util::LoggerWrapper logger;
    std::unordered_set<std::string> passedKeys;
    SenderAccess access("pkg", "module", "camera", logger, dispatcher, passedKeys);
    EXPECT_FALSE(
        ibmw::transport::SenderRef(access.NativeHandle()).RegisterLoanedPodTopic("Frame", FRAME_SIZE, FRAME_ALIGNMENT));
    EXPECT_EQ(rejecting.registration_calls, 1);
    EXPECT_EQ(fallback.registration_calls, 0);
}

} // namespace
} // namespace ibmw::runtime::core::transport
