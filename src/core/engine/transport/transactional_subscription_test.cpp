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

#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <future>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "cpp/transport/transport_handle.h"
#include "cpp/util/string.h"
#include "engine/transport/transport_driver_dispatcher.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace ibmw::runtime::core::transport {
namespace {

class FakeSubscription final : public LoanedSubscriptionHandle {
public:
    void Stop() noexcept override { ++stopCalls; }
    bool Close(std::chrono::milliseconds timeout) noexcept override
    {
        ++closeCalls;
        lastCloseTimeout = timeout;
        return close ? close(timeout) : true;
    }

    int stopCalls = 0;
    int closeCalls = 0;
    std::chrono::milliseconds lastCloseTimeout{0};
    std::function<bool(std::chrono::milliseconds)> close;
};

class ResidualCallbackDriver final : public TransportDriver, public RetainedLoanCapabilityV1 {
public:
    ResidualCallbackDriver(std::string name, bool onMessageResult, bool attachResult, bool retainedResult = true)
        : name_(std::move(name)),
          onMessageResult_(onMessageResult),
          attachResult_(attachResult),
          retainedResult_(retainedResult)
    {}

    std::string_view Name() const noexcept override { return name_; }
    IBMW_DECLARE_DRIVER_SLOT("transactional-subscription-test")
    void Initialize(YAML::Node) override {}
    void Start() override {}
    void Shutdown() override
    {
        if (messageHandler_ != nullptr) {
            shutdownSawValidHandler_ =
                !messageHandler_->info.msg_type.empty() && !messageHandler_->info.topic_name.empty();
        }
    }
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return false; }
    bool OnMessage(const MessageHandlerWrapper& handler) noexcept override
    {
        ++onMessageCalls_;
        messageHandler_ = &handler;
        return onMessageResult_;
    }
    bool AttachLoaned(const LoanedMessageHandlerWrapper& handler) noexcept override
    {
        loanedCallback_ = handler.callback;
        return attachResult_;
    }
    std::unique_ptr<LoanedSubscriptionHandle> AttachLoanedRetained(const LoanedMessageHandlerWrapper& handler,
                                                                   RetainedLoanOptions) noexcept override
    {
        loanedCallback_ = handler.callback;
        if (!retainedResult_) {
            return nullptr;
        }
        auto subscription = std::make_unique<FakeSubscription>();
        subscription_ = subscription.get();
        return subscription;
    }
    void Send(MessageFrame&) noexcept override {}

    void TriggerMessage(int& releases, const internal::CallbackInvocationEnvelopeV1* envelope = nullptr)
    {
        ASSERT_NE(messageHandler_, nullptr);
        TransportInfo info;
        MessageFrame frame{.info = info};
        messageHandler_->callback(frame, [&releases] { ++releases; }, envelope);
    }

    void TriggerLoaned(int& releases)
    {
        ASSERT_TRUE(loanedCallback_);
        loanedCallback_(nullptr, nullptr, 0, [&releases] { ++releases; });
    }

    FakeSubscription* Subscription() const { return subscription_; }
    const MessageHandlerWrapper* MessageHandler() const { return messageHandler_; }
    int OnMessageCalls() const { return onMessageCalls_; }
    void SetOnMessageResult(bool result) { onMessageResult_ = result; }
    bool ShutdownSawValidHandler() const { return shutdownSawValidHandler_; }

private:
    std::string name_;
    bool onMessageResult_;
    bool attachResult_;
    bool retainedResult_;
    int onMessageCalls_ = 0;
    bool shutdownSawValidHandler_ = false;
    const MessageHandlerWrapper* messageHandler_ = nullptr;
    LoanedMessageHandlerCallback loanedCallback_;
    FakeSubscription* subscription_ = nullptr;
};

ibmw_type_support_base_t MakeTypeSupport()
{
    ibmw_type_support_base_t result{};
    result.type_name = [](void*) { return ibmw::util::ToIbmwStringView("Frame"); };
    return result;
}

// A handler for message "Frame" on topic "camera" of module "module" in package "pkg".
MessageHandlerWrapper MakeCameraHandler(MessageCallback callback)
{
    MessageHandlerWrapper handler;
    handler.info.msg_type = "Frame";
    handler.info.topic_name = "camera";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    handler.callback = std::move(callback);
    return handler;
}

MessageHandlerAccessInfoWrapper CameraAccessInfo(const ibmw_type_support_base_t* typeSupport,
                                                 ibmw_function_base_t* callback)
{
    return MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                           .module_name = "module",
                                           .topic_name = "camera",
                                           .msg_type_support = typeSupport,
                                           .callback = callback};
}

// Initializes the dispatcher with one driver that offers retained loans.
void InitializeRetainedDispatcher(TransportDriverDispatcher& dispatcher, TransportCatalog& catalog,
                                  ResidualCallbackDriver& driver)
{
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"retained"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&driver)});
    dispatcher.Initialize();
}

// Initializes the dispatcher with two ordinary subscriber drivers, in order.
void InitializeSubscribeDispatcher(TransportDriverDispatcher& dispatcher, TransportCatalog& catalog,
                                   FrameworkAsyncTransportFilterBus& filters, ResidualCallbackDriver& first,
                                   ResidualCallbackDriver& second)
{
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.SetSubTopicsDriversRules({{".*", {std::string(first.Name()), std::string(second.Name())}}});
    dispatcher.RegisterTransportDriver(&first);
    dispatcher.RegisterTransportDriver(&second);
    dispatcher.Initialize();
}

class TransactionalSubscription : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (const char* value = std::getenv("IBMW_CORE_METRICS")) {
            savedMode_ = value;
        }
        unsetenv("IBMW_CORE_METRICS");
#ifdef IBMW_ENABLE_CORE_METRICS
        observability::CoreMetricsController().Initialize(this);
#endif
    }

    void TearDown() override
    {
#ifdef IBMW_ENABLE_CORE_METRICS
        EXPECT_TRUE(observability::CoreMetricsController().FinalizeSnapshot(this));
#endif
        if (savedMode_) {
            setenv("IBMW_CORE_METRICS", savedMode_->c_str(), 1);
        } else {
            unsetenv("IBMW_CORE_METRICS");
        }
    }

private:
    std::optional<std::string> savedMode_;
};

struct CallbackBoundaryOrder final {
    int next = 1;
    int enterOrder = 0;
    int callbackOrder = 0;
    int exitOrder = 0;
    uint64_t registrationId = 0;
    uint32_t status = 99;
};

void RecordCallbackEnter(void* opaque, uint64_t registrationId) noexcept
{
    auto& order = *static_cast<CallbackBoundaryOrder*>(opaque);
    order.enterOrder = order.next++;
    order.registrationId = registrationId;
}

void RecordCallbackExit(void* opaque, uint32_t status) noexcept
{
    auto& order = *static_cast<CallbackBoundaryOrder*>(opaque);
    order.exitOrder = order.next++;
    order.status = status;
}

TEST_F(TransactionalSubscription, CallbackEnvelopeEntersAfterFilterAtFinalBusinessBoundary)
{
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("accepting", true, false);
    CallbackBoundaryOrder order;
    FrameworkAsyncTransportFilter filter([&order](MessageFrame& message, FrameworkAsyncTransportHandle&& next) {
        EXPECT_EQ(order.next++, 1);
        next(message);
    });
    filters.RegisterFilter("ordering", std::move(filter));
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.SetSubscribeFiltersRules({{".*", {"ordering"}}});
    dispatcher.SetSubTopicsDriversRules({{".*", {"accepting"}}});
    dispatcher.RegisterTransportDriver(&driver);
    dispatcher.Initialize();

    MessageHandlerWrapper handler;
    handler.info.msg_type = "Frame";
    handler.info.topic_name = "camera";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    handler.callback = [&order](MessageFrame&, std::function<void()>&& release,
                                const internal::CallbackInvocationEnvelopeV1*) {
        order.callbackOrder = order.next++;
        release();
    };
    ASSERT_TRUE(dispatcher.OnMessage(std::move(handler)));
    ASSERT_NE(driver.MessageHandler(), nullptr);

    const internal::CallbackInvocationEnvelopeV1 envelope{.abi_version = internal::kCallbackInvocationEnvelopeAbiV1,
                                                          .struct_size = sizeof(internal::CallbackInvocationEnvelopeV1),
                                                          .flags = internal::kCallbackInvocationEnvelopeValid,
                                                          .reserved = 0,
                                                          .context = &order,
                                                          .enter = &RecordCallbackEnter,
                                                          .exit = &RecordCallbackExit};
    int releases = 0;
    driver.TriggerMessage(releases, &envelope);

    EXPECT_EQ(order.enterOrder, 2);
    EXPECT_EQ(order.callbackOrder, 3);
    EXPECT_EQ(order.exitOrder, 4);
    EXPECT_EQ(order.registrationId, driver.MessageHandler()->callback_registration_id);
    EXPECT_EQ(order.status, 0U);
    EXPECT_EQ(releases, 1);
}

TEST_F(TransactionalSubscription, AllDriverFailuresAllowSameKeyRetry)
{
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver accepting("accepting", false, false);
    ResidualCallbackDriver rejecting("rejecting", false, false);
    InitializeSubscribeDispatcher(dispatcher, catalog, filters, accepting, rejecting);

    int callbackCalls = 0;
    MessageHandlerWrapper handler = MakeCameraHandler([&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                                                       const internal::CallbackInvocationEnvelopeV1*) {
        ++callbackCalls;
        release();
    });

    EXPECT_FALSE(dispatcher.OnMessage(std::move(handler)));
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), nullptr);
    EXPECT_EQ(accepting.OnMessageCalls(), 1);
    EXPECT_EQ(rejecting.OnMessageCalls(), 1);
    ASSERT_NE(accepting.MessageHandler(), nullptr);
    EXPECT_EQ(accepting.MessageHandler()->info.msg_type, "Frame");
    EXPECT_EQ(accepting.MessageHandler()->info.topic_name, "camera");
    const uint64_t failedRegistrationId = accepting.MessageHandler()->callback_registration_id;
    EXPECT_NE(failedRegistrationId, 0U);
    ASSERT_NE(rejecting.MessageHandler(), nullptr);
    EXPECT_EQ(rejecting.MessageHandler()->callback_registration_id, failedRegistrationId);

    int releases = 0;
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 0);
    EXPECT_EQ(releases, 1);

    accepting.SetOnMessageResult(true);
    MessageHandlerWrapper retryHandler =
        MakeCameraHandler([&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                           const internal::CallbackInvocationEnvelopeV1*) {
            ++callbackCalls;
            release();
        });
    EXPECT_TRUE(dispatcher.OnMessage(std::move(retryHandler)));
    EXPECT_EQ(accepting.OnMessageCalls(), 2);
    EXPECT_EQ(rejecting.OnMessageCalls(), 2);
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), accepting.MessageHandler());
    EXPECT_GT(accepting.MessageHandler()->callback_registration_id, failedRegistrationId);
    EXPECT_EQ(rejecting.MessageHandler()->callback_registration_id,
              accepting.MessageHandler()->callback_registration_id);
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
}

TEST_F(TransactionalSubscription, AccessOnMessageFailureDisablesResidualCallback)
{
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver accepting("accepting", false, false);
    ResidualCallbackDriver rejecting("rejecting", false, false);
    InitializeSubscribeDispatcher(dispatcher, catalog, filters, accepting, rejecting);

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::MessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                               ibmw_function_base_t*) { ++callbackCalls; });
    EXPECT_FALSE(dispatcher.OnMessage(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                      .module_name = "module",
                                                                      .topic_name = "camera",
                                                                      .msg_type_support = &typeSupport,
                                                                      .callback = callback.NativeHandle()}));
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), nullptr);
    ASSERT_NE(accepting.MessageHandler(), nullptr);
    EXPECT_EQ(accepting.MessageHandler()->info.msg_type, "Frame");
    const uint64_t failedRegistrationId = accepting.MessageHandler()->callback_registration_id;
    EXPECT_NE(failedRegistrationId, 0U);
    ASSERT_NE(rejecting.MessageHandler(), nullptr);
    EXPECT_EQ(rejecting.MessageHandler()->callback_registration_id, failedRegistrationId);

    int releases = 0;
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 0);
    EXPECT_EQ(releases, 1);

    accepting.SetOnMessageResult(true);
    EXPECT_TRUE(dispatcher.OnMessage(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                     .module_name = "module",
                                                                     .topic_name = "camera",
                                                                     .msg_type_support = &typeSupport,
                                                                     .callback = callback.NativeHandle()}));
    EXPECT_EQ(accepting.OnMessageCalls(), 2);
    EXPECT_EQ(rejecting.OnMessageCalls(), 2);
    EXPECT_GT(accepting.MessageHandler()->callback_registration_id, failedRegistrationId);
    EXPECT_EQ(rejecting.MessageHandler()->callback_registration_id,
              accepting.MessageHandler()->callback_registration_id);
}

TEST_F(TransactionalSubscription, AnySuccessfulOrdinaryDriverKeepsCallbackEnabled)
{
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver rejecting("rejecting", false, false);
    ResidualCallbackDriver accepting("accepting", true, false);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.SetSubTopicsDriversRules({{".*", {"rejecting", "accepting"}}});
    dispatcher.RegisterTransportDriver(&rejecting);
    dispatcher.RegisterTransportDriver(&accepting);
    dispatcher.Initialize();

    int callbackCalls = 0;
    MessageHandlerWrapper handler = MakeCameraHandler([&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                                                       const internal::CallbackInvocationEnvelopeV1*) {
        ++callbackCalls;
        release();
    });
    constexpr uint64_t callerSuppliedRegistrationId = 741;
    handler.callback_registration_id = callerSuppliedRegistrationId;

    EXPECT_TRUE(dispatcher.OnMessage(std::move(handler)));
    ASSERT_NE(rejecting.MessageHandler(), nullptr);
    ASSERT_NE(accepting.MessageHandler(), nullptr);
    const uint64_t dispatcherRegistrationId = accepting.MessageHandler()->callback_registration_id;
    EXPECT_NE(dispatcherRegistrationId, 0U);
    EXPECT_NE(dispatcherRegistrationId, callerSuppliedRegistrationId);
    EXPECT_EQ(rejecting.MessageHandler()->callback_registration_id, dispatcherRegistrationId);
    EXPECT_NE(rejecting.MessageHandler(), accepting.MessageHandler());
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), accepting.MessageHandler());
    MessageHandlerWrapper duplicate =
        MakeCameraHandler([](MessageFrame&, std::function<void()>&& release,
                             const internal::CallbackInvocationEnvelopeV1*) { release(); });
    EXPECT_FALSE(dispatcher.OnMessage(std::move(duplicate)));
    EXPECT_EQ(rejecting.OnMessageCalls(), 1);
    EXPECT_EQ(accepting.OnMessageCalls(), 1);
    EXPECT_EQ(rejecting.MessageHandler()->info.msg_type, "Frame");
    EXPECT_EQ(accepting.MessageHandler()->info.topic_name, "camera");
    int releases = 0;
    rejecting.TriggerMessage(releases);
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
    dispatcher.Shutdown();
    EXPECT_TRUE(rejecting.ShutdownSawValidHandler());
    EXPECT_TRUE(accepting.ShutdownSawValidHandler());
}

TEST_F(TransactionalSubscription, OrdinaryRegistrationWithoutDriversErasesCatalogEntry)
{
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.Initialize();

    MessageHandlerWrapper handler;
    handler.info.msg_type = "Frame";
    handler.info.topic_name = "camera";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    handler.callback = [](MessageFrame&, std::function<void()>&& release,
                          const internal::CallbackInvocationEnvelopeV1*) { release(); };

    EXPECT_FALSE(dispatcher.OnMessage(std::move(handler)));
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), nullptr);
    EXPECT_TRUE(catalog.GetMessageHandlerWrapperMap().empty());
    EXPECT_TRUE(catalog.GetSubTopicIndexMap().empty());
}

TEST_F(TransactionalSubscription, FailedLoanAttachDisablesEveryResidualCallback)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver first("first", false, false);
    ResidualCallbackDriver second("second", false, false);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"first", "second"}}});
    dispatcher.RegisterTransportDriver(&first);
    dispatcher.RegisterTransportDriver(&second);
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t,
                                                                     ibmw_function_base_t*) { ++callbackCalls; });
    EXPECT_FALSE(dispatcher.AttachLoaned(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                         .module_name = "module",
                                                                         .topic_name = "camera",
                                                                         .msg_type_support = &typeSupport,
                                                                         .callback = callback.NativeHandle()}));

    int releases = 0;
    first.TriggerLoaned(releases);
    second.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 0);
    EXPECT_EQ(releases, 2);
}

TEST_F(TransactionalSubscription, LoanedFirstSuccessDisablesOnlyFailedDriverGate)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver first("first", false, false);
    ResidualCallbackDriver second("second", false, true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"first", "second"}}});
    dispatcher.RegisterTransportDriver(&first);
    dispatcher.RegisterTransportDriver(&second);
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t,
                                                                     ibmw_function_base_t*) { ++callbackCalls; });
    EXPECT_TRUE(dispatcher.AttachLoaned(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                        .module_name = "module",
                                                                        .topic_name = "camera",
                                                                        .msg_type_support = &typeSupport,
                                                                        .callback = callback.NativeHandle()}));

    int releases = 0;
    first.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 0);
    second.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
}

TEST_F(TransactionalSubscription, MetricsOffLoanedCallbackCanConsumeReleaseExactlyOnce)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("driver", false, true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"driver"}}});
    dispatcher.RegisterTransportDriver(&driver);
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t, ibmw_function_base_t* releaseHandle) {
        ++callbackCalls;
        ibmw::transport::SubscriberReleaseCallback release(releaseHandle);
        release();
    });
    ASSERT_TRUE(dispatcher.AttachLoaned(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                        .module_name = "module",
                                                                        .topic_name = "camera",
                                                                        .msg_type_support = &typeSupport,
                                                                        .callback = callback.NativeHandle()}));

    int releases = 0;
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 1);
}

#ifdef IBMW_ENABLE_CORE_METRICS
TEST_F(TransactionalSubscription, FrozenMetricsRegistrationStillProbesUntilDriverSuccess)
{
    ASSERT_EQ(setenv("IBMW_CORE_METRICS", "counters", 1), 0);
    auto& metrics = observability::CoreMetricsController();
    metrics.ResetForTesting();
    metrics.Initialize(this);
    metrics.Start(this);

    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver first("first", false, false);
    ResidualCallbackDriver second("second", false, true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"first", "second"}}});
    dispatcher.RegisterTransportDriver(&first);
    dispatcher.RegisterTransportDriver(&second);
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t,
                                                                     ibmw_function_base_t*) { ++callbackCalls; });
    EXPECT_TRUE(dispatcher.AttachLoaned(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                        .module_name = "module",
                                                                        .topic_name = "camera",
                                                                        .msg_type_support = &typeSupport,
                                                                        .callback = callback.NativeHandle()}));

    int releases = 0;
    first.TriggerLoaned(releases);
    second.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
}
#endif

TEST_F(TransactionalSubscription, RetainedFirstSuccessDisablesRejectedDriverGate)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver first("first", false, false, false);
    ResidualCallbackDriver second("second", false, false, true);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"first", "second"}}});
    dispatcher.RegisterTransportDriver(
        &first, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&first)});
    dispatcher.RegisterTransportDriver(
        &second, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&second)});
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t,
                                                                     ibmw_function_base_t*) { ++callbackCalls; });
    auto handle = dispatcher.AttachLoanedRetained(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                                  .module_name = "module",
                                                                                  .topic_name = "camera",
                                                                                  .msg_type_support = &typeSupport,
                                                                                  .callback = callback.NativeHandle()},
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);

    int releases = 0;
    first.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 0);
    second.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
}

TEST_F(TransactionalSubscription, RetainedStopAndCloseDisableResidualCallback)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("retained", false, false);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"retained"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&driver)});
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback([&callbackCalls](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t,
                                                                     ibmw_function_base_t*) { ++callbackCalls; });
    auto handle = dispatcher.AttachLoanedRetained(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                                  .module_name = "module",
                                                                                  .topic_name = "camera",
                                                                                  .msg_type_support = &typeSupport,
                                                                                  .callback = callback.NativeHandle()},
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);

    int releases = 0;
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    handle->Stop();
    EXPECT_EQ(driver.Subscription()->stopCalls, 1);
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_TRUE(handle->Close(std::chrono::milliseconds(1)));
    EXPECT_EQ(driver.Subscription()->closeCalls, 1);
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 3);
}

TEST_F(TransactionalSubscription, RetainedCallbackCanStopItsOwnHandle)
{
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("retained", false, false);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"retained"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&driver)});
    dispatcher.Initialize();

    auto typeSupport = MakeTypeSupport();
    LoanedSubscriptionHandle* handlePtr = nullptr;
    int callbackCalls = 0;
    ibmw::transport::LoanedMessageCallback callback(
        [&callbackCalls, &handlePtr](const ibmw_transport_context_base_t*, const void*, size_t, ibmw_function_base_t*) {
            ++callbackCalls;
            ASSERT_NE(handlePtr, nullptr);
            handlePtr->Stop();
        });
    auto handle = dispatcher.AttachLoanedRetained(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                                  .module_name = "module",
                                                                                  .topic_name = "camera",
                                                                                  .msg_type_support = &typeSupport,
                                                                                  .callback = callback.NativeHandle()},
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);
    handlePtr = handle.get();

    int releases = 0;
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(driver.Subscription()->stopCalls, 1);
    EXPECT_EQ(releases, 1);
}

TEST_F(TransactionalSubscription, RetainedStopReturnsWhileCallbackIsBlocked)
{
    using namespace std::chrono_literals;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("retained", false, false);
    InitializeRetainedDispatcher(dispatcher, catalog, driver);

    std::mutex mutex;
    std::condition_variable state;
    bool entered = false;
    bool releaseCallback = false;
    int callbackCalls = 0;
    auto typeSupport = MakeTypeSupport();
    ibmw::transport::LoanedMessageCallback callback(
        [&callbackCalls, &mutex, &entered, &state, &releaseCallback](const ibmw_transport_context_base_t*, const void*,
                                                                     size_t, ibmw_function_base_t*) {
            ++callbackCalls;
            std::unique_lock lock(mutex);
            entered = true;
            state.notify_all();
            state.wait(lock, [&releaseCallback] { return releaseCallback; });
        });
    auto handle = dispatcher.AttachLoanedRetained(CameraAccessInfo(&typeSupport, callback.NativeHandle()),
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);

    int releases = 0;
    std::thread invoking([&driver, &releases] { driver.TriggerLoaned(releases); });
    {
        std::unique_lock lock(mutex);
        state.wait(lock, [&entered] { return entered; });
    }
    auto stopped = std::async(std::launch::async, [&handle] { handle->Stop(); });
    EXPECT_EQ(stopped.wait_for(200ms), std::future_status::timeout);
    {
        std::lock_guard lock(mutex);
        releaseCallback = true;
    }
    state.notify_all();
    EXPECT_EQ(stopped.wait_for(200ms), std::future_status::ready);
    stopped.get();
    invoking.join();
    EXPECT_EQ(driver.Subscription()->stopCalls, 1);
    EXPECT_EQ(callbackCalls, 1);
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
}

TEST_F(TransactionalSubscription, RetainedCloseUsesInnerTimeoutBudget)
{
    using namespace std::chrono_literals;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("retained", false, false);
    InitializeRetainedDispatcher(dispatcher, catalog, driver);

    std::mutex mutex;
    std::condition_variable state;
    bool entered = false;
    bool releaseCallback = false;
    auto typeSupport = MakeTypeSupport();
    ibmw::transport::LoanedMessageCallback callback(
        [&mutex, &entered, &state, &releaseCallback](const ibmw_transport_context_base_t*, const void*, size_t,
                                                     ibmw_function_base_t*) {
            std::unique_lock lock(mutex);
            entered = true;
            state.notify_all();
            state.wait(lock, [&releaseCallback] { return releaseCallback; });
        });
    auto handle = dispatcher.AttachLoanedRetained(CameraAccessInfo(&typeSupport, callback.NativeHandle()),
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);
    driver.Subscription()->close = [](std::chrono::milliseconds timeout) {
        std::this_thread::sleep_for(timeout);
        return false;
    };

    int releases = 0;
    std::thread invoking([&driver, &releases] { driver.TriggerLoaned(releases); });
    {
        std::unique_lock lock(mutex);
        state.wait(lock, [&entered] { return entered; });
    }
    constexpr auto timeout = 40ms;
    auto closed = std::async(std::launch::async, [&handle] { return handle->Close(timeout); });
    const auto status = closed.wait_for(250ms);
    {
        std::lock_guard lock(mutex);
        releaseCallback = true;
    }
    state.notify_all();
    invoking.join();

    EXPECT_EQ(status, std::future_status::ready);
    EXPECT_FALSE(closed.get());
    EXPECT_EQ(driver.Subscription()->closeCalls, 1);
    EXPECT_EQ(driver.Subscription()->lastCloseTimeout, timeout);
    EXPECT_EQ(releases, 1);
}

// COMM-004: Clear() must leave a callable pass-through, not an empty function
// (InvokeTransport() does not check), and must drop the per-topic names.
TEST(FrameworkAsyncFilterClear, CollectorClearRestoresPassThrough)
{
    FrameworkAsyncTransportFilter filter([](MessageFrame&, FrameworkAsyncTransportHandle&&) { /* swallow */ });
    FrameworkAsyncTransportFilterCollector collector;
    collector.RegisterFilter(filter);
    collector.Clear();

    TransportInfo info;
    MessageFrame frame{.info = info};
    int calls = 0;
    collector.InvokeTransport([&calls](MessageFrame&) { ++calls; }, frame);
    EXPECT_EQ(calls, 1);
}

TEST(FrameworkAsyncFilterClear, BusClearDropsFilterNames)
{
    FrameworkAsyncTransportFilterBus filters;
    filters.RegisterFilter(
        "f", FrameworkAsyncTransportFilter([](MessageFrame& m, FrameworkAsyncTransportHandle&& h) { h(m); }));
    filters.CreateFilterCollector("topic", {"f"});
    ASSERT_EQ(filters.GetFilterNameVec("topic").size(), 1u);
    filters.Clear();
    EXPECT_TRUE(filters.GetFilterNameVec("topic").empty());
    EXPECT_TRUE(filters.GetAllFiltersName().empty());
}

struct ThrowingSubscriberSetup {
    TransportCatalog catalog;
    FrameworkAsyncTransportFilterBus filters;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver{"accepting", true, false};

    explicit ThrowingSubscriberSetup(MessageCallback callback)
    {
        dispatcher.SetTransportCatalog(&catalog);
        dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
        dispatcher.SetSubTopicsDriversRules({{".*", {"accepting"}}});
        dispatcher.RegisterTransportDriver(&driver);
        dispatcher.Initialize();
        MessageHandlerWrapper handler;
        handler.info.msg_type = "Frame";
        handler.info.topic_name = "camera";
        handler.info.pkg_path = "pkg";
        handler.info.module_name = "module";
        handler.callback = std::move(callback);
        EXPECT_TRUE(dispatcher.OnMessage(std::move(handler)));
    }
};

// COMM-019: a subscriber throwing a non-std exception must not unwind into the
// driver thread; the message is still released exactly once.
TEST_F(TransactionalSubscription, SubscriberNonStdExceptionIsContained)
{
    ThrowingSubscriberSetup s(
        [](MessageFrame&, std::function<void()>&&, const internal::CallbackInvocationEnvelopeV1*) { throw 42; });
    ASSERT_NE(s.driver.MessageHandler(), nullptr);
    int releases = 0;
    EXPECT_NO_THROW(s.driver.TriggerMessage(releases));
    EXPECT_EQ(releases, 1);
}

// COMM-018: the driver's release callback runs from a shared_ptr deleter; if it
// throws, the process must not std::terminate.
TEST_F(TransactionalSubscription, ThrowingReleaseCallbackIsContained)
{
    ThrowingSubscriberSetup s(
        [](MessageFrame&, std::function<void()>&&, const internal::CallbackInvocationEnvelopeV1*) {});
    ASSERT_NE(s.driver.MessageHandler(), nullptr);
    TransportInfo info;
    MessageFrame frame{.info = info};
    int releases = 0;
    EXPECT_NO_THROW(s.driver.MessageHandler()->callback(
        frame,
        [&releases] {
            ++releases;
            throw std::runtime_error("release failed");
        },
        nullptr));
    EXPECT_EQ(releases, 1);
}

} // namespace
} // namespace ibmw::runtime::core::transport
