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
    void Stop() noexcept override { ++stop_calls; }
    bool Close(std::chrono::milliseconds timeout) noexcept override
    {
        ++close_calls;
        last_close_timeout = timeout;
        return close ? close(timeout) : true;
    }

    int stop_calls = 0;
    int close_calls = 0;
    std::chrono::milliseconds last_close_timeout{0};
    std::function<bool(std::chrono::milliseconds)> close;
};

class ResidualCallbackDriver final : public TransportDriver, public RetainedLoanCapabilityV1 {
public:
    ResidualCallbackDriver(std::string name, bool onMessageResult, bool attachResult, bool retainedResult = true)
        : name_(std::move(name)),
          on_message_result_(onMessageResult),
          attach_result_(attachResult),
          retained_result_(retainedResult)
    {}

    std::string_view Name() const noexcept override { return name_; }
    IBMW_DECLARE_DRIVER_SLOT("transactional-subscription-test")
    void Initialize(YAML::Node) override {}
    void Start() override {}
    void Shutdown() override
    {
        if (message_handler_ != nullptr) {
            shutdown_saw_valid_handler_ =
                !message_handler_->info.msg_type.empty() && !message_handler_->info.topic_name.empty();
        }
    }
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return false; }
    bool OnMessage(const MessageHandlerWrapper& handler) noexcept override
    {
        ++on_message_calls_;
        message_handler_ = &handler;
        return on_message_result_;
    }
    bool AttachLoaned(const LoanedMessageHandlerWrapper& handler) noexcept override
    {
        loaned_callback_ = handler.callback;
        return attach_result_;
    }
    std::unique_ptr<LoanedSubscriptionHandle> AttachLoanedRetained(const LoanedMessageHandlerWrapper& handler,
                                                                   RetainedLoanOptions) noexcept override
    {
        loaned_callback_ = handler.callback;
        if (!retained_result_) {
            return nullptr;
        }
        auto subscription = std::make_unique<FakeSubscription>();
        subscription_ = subscription.get();
        return subscription;
    }
    void Send(MessageFrame&) noexcept override {}

    void TriggerMessage(int& releases, const internal::CallbackInvocationEnvelopeV1* envelope = nullptr)
    {
        ASSERT_NE(message_handler_, nullptr);
        TransportInfo info;
        MessageFrame frame{.info = info};
        message_handler_->callback(frame, [&releases] { ++releases; }, envelope);
    }

    void TriggerLoaned(int& releases)
    {
        ASSERT_TRUE(loaned_callback_);
        loaned_callback_(nullptr, nullptr, 0, [&releases] { ++releases; });
    }

    FakeSubscription* subscription() const { return subscription_; }
    const MessageHandlerWrapper* message_handler() const { return message_handler_; }
    int on_message_calls() const { return on_message_calls_; }
    void set_on_message_result(bool result) { on_message_result_ = result; }
    bool shutdown_saw_valid_handler() const { return shutdown_saw_valid_handler_; }

private:
    std::string name_;
    bool on_message_result_;
    bool attach_result_;
    bool retained_result_;
    int on_message_calls_ = 0;
    bool shutdown_saw_valid_handler_ = false;
    const MessageHandlerWrapper* message_handler_ = nullptr;
    LoanedMessageHandlerCallback loaned_callback_;
    FakeSubscription* subscription_ = nullptr;
};

ibmw_type_support_base_t MakeTypeSupport()
{
    ibmw_type_support_base_t result{};
    result.type_name = [](void*) { return ibmw::util::ToIbmwStringView("Frame"); };
    return result;
}

class TransactionalSubscription : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (const char* value = std::getenv("IBMW_CORE_METRICS")) {
            saved_mode_ = value;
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
        if (saved_mode_) {
            setenv("IBMW_CORE_METRICS", saved_mode_->c_str(), 1);
        } else {
            unsetenv("IBMW_CORE_METRICS");
        }
    }

private:
    std::optional<std::string> saved_mode_;
};

struct CallbackBoundaryOrder final {
    int next = 1;
    int enter_order = 0;
    int callback_order = 0;
    int exit_order = 0;
    uint64_t registration_id = 0;
    uint32_t status = 99;
};

void RecordCallbackEnter(void* opaque, uint64_t registrationId) noexcept
{
    auto& order = *static_cast<CallbackBoundaryOrder*>(opaque);
    order.enter_order = order.next++;
    order.registration_id = registrationId;
}

void RecordCallbackExit(void* opaque, uint32_t status) noexcept
{
    auto& order = *static_cast<CallbackBoundaryOrder*>(opaque);
    order.exit_order = order.next++;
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
        order.callback_order = order.next++;
        release();
    };
    ASSERT_TRUE(dispatcher.OnMessage(std::move(handler)));
    ASSERT_NE(driver.message_handler(), nullptr);

    const internal::CallbackInvocationEnvelopeV1 envelope{.abi_version = internal::kCallbackInvocationEnvelopeAbiV1,
                                                          .struct_size = sizeof(internal::CallbackInvocationEnvelopeV1),
                                                          .flags = internal::kCallbackInvocationEnvelopeValid,
                                                          .reserved = 0,
                                                          .context = &order,
                                                          .enter = &RecordCallbackEnter,
                                                          .exit = &RecordCallbackExit};
    int releases = 0;
    driver.TriggerMessage(releases, &envelope);

    EXPECT_EQ(order.enter_order, 2);
    EXPECT_EQ(order.callback_order, 3);
    EXPECT_EQ(order.exit_order, 4);
    EXPECT_EQ(order.registration_id, driver.message_handler()->callback_registration_id);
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
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.SetSubTopicsDriversRules({{".*", {"accepting", "rejecting"}}});
    dispatcher.RegisterTransportDriver(&accepting);
    dispatcher.RegisterTransportDriver(&rejecting);
    dispatcher.Initialize();

    int callbackCalls = 0;
    MessageHandlerWrapper handler;
    handler.info.msg_type = "Frame";
    handler.info.topic_name = "camera";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    handler.callback = [&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                        const internal::CallbackInvocationEnvelopeV1*) {
        ++callbackCalls;
        release();
    };

    EXPECT_FALSE(dispatcher.OnMessage(std::move(handler)));
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), nullptr);
    EXPECT_EQ(accepting.on_message_calls(), 1);
    EXPECT_EQ(rejecting.on_message_calls(), 1);
    ASSERT_NE(accepting.message_handler(), nullptr);
    EXPECT_EQ(accepting.message_handler()->info.msg_type, "Frame");
    EXPECT_EQ(accepting.message_handler()->info.topic_name, "camera");
    const uint64_t failedRegistrationId = accepting.message_handler()->callback_registration_id;
    EXPECT_NE(failedRegistrationId, 0U);
    ASSERT_NE(rejecting.message_handler(), nullptr);
    EXPECT_EQ(rejecting.message_handler()->callback_registration_id, failedRegistrationId);

    int releases = 0;
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 0);
    EXPECT_EQ(releases, 1);

    accepting.set_on_message_result(true);
    MessageHandlerWrapper retryHandler;
    retryHandler.info.msg_type = "Frame";
    retryHandler.info.topic_name = "camera";
    retryHandler.info.pkg_path = "pkg";
    retryHandler.info.module_name = "module";
    retryHandler.callback = [&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                             const internal::CallbackInvocationEnvelopeV1*) {
        ++callbackCalls;
        release();
    };
    EXPECT_TRUE(dispatcher.OnMessage(std::move(retryHandler)));
    EXPECT_EQ(accepting.on_message_calls(), 2);
    EXPECT_EQ(rejecting.on_message_calls(), 2);
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), accepting.message_handler());
    EXPECT_GT(accepting.message_handler()->callback_registration_id, failedRegistrationId);
    EXPECT_EQ(rejecting.message_handler()->callback_registration_id,
              accepting.message_handler()->callback_registration_id);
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
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&filters);
    dispatcher.SetSubTopicsDriversRules({{".*", {"accepting", "rejecting"}}});
    dispatcher.RegisterTransportDriver(&accepting);
    dispatcher.RegisterTransportDriver(&rejecting);
    dispatcher.Initialize();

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
    ASSERT_NE(accepting.message_handler(), nullptr);
    EXPECT_EQ(accepting.message_handler()->info.msg_type, "Frame");
    const uint64_t failedRegistrationId = accepting.message_handler()->callback_registration_id;
    EXPECT_NE(failedRegistrationId, 0U);
    ASSERT_NE(rejecting.message_handler(), nullptr);
    EXPECT_EQ(rejecting.message_handler()->callback_registration_id, failedRegistrationId);

    int releases = 0;
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 0);
    EXPECT_EQ(releases, 1);

    accepting.set_on_message_result(true);
    EXPECT_TRUE(dispatcher.OnMessage(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                     .module_name = "module",
                                                                     .topic_name = "camera",
                                                                     .msg_type_support = &typeSupport,
                                                                     .callback = callback.NativeHandle()}));
    EXPECT_EQ(accepting.on_message_calls(), 2);
    EXPECT_EQ(rejecting.on_message_calls(), 2);
    EXPECT_GT(accepting.message_handler()->callback_registration_id, failedRegistrationId);
    EXPECT_EQ(rejecting.message_handler()->callback_registration_id,
              accepting.message_handler()->callback_registration_id);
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
    MessageHandlerWrapper handler;
    handler.info.msg_type = "Frame";
    handler.info.topic_name = "camera";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    constexpr uint64_t callerSuppliedRegistrationId = 741;
    handler.callback_registration_id = callerSuppliedRegistrationId;
    handler.callback = [&callbackCalls](MessageFrame&, std::function<void()>&& release,
                                        const internal::CallbackInvocationEnvelopeV1*) {
        ++callbackCalls;
        release();
    };

    EXPECT_TRUE(dispatcher.OnMessage(std::move(handler)));
    ASSERT_NE(rejecting.message_handler(), nullptr);
    ASSERT_NE(accepting.message_handler(), nullptr);
    const uint64_t dispatcherRegistrationId = accepting.message_handler()->callback_registration_id;
    EXPECT_NE(dispatcherRegistrationId, 0U);
    EXPECT_NE(dispatcherRegistrationId, callerSuppliedRegistrationId);
    EXPECT_EQ(rejecting.message_handler()->callback_registration_id, dispatcherRegistrationId);
    EXPECT_NE(rejecting.message_handler(), accepting.message_handler());
    EXPECT_EQ(catalog.GetMessageHandlerWrapperPtr("Frame", "camera", "pkg", "module"), accepting.message_handler());
    MessageHandlerWrapper duplicate;
    duplicate.info.msg_type = "Frame";
    duplicate.info.topic_name = "camera";
    duplicate.info.pkg_path = "pkg";
    duplicate.info.module_name = "module";
    duplicate.callback = [](MessageFrame&, std::function<void()>&& release,
                            const internal::CallbackInvocationEnvelopeV1*) { release(); };
    EXPECT_FALSE(dispatcher.OnMessage(std::move(duplicate)));
    EXPECT_EQ(rejecting.on_message_calls(), 1);
    EXPECT_EQ(accepting.on_message_calls(), 1);
    EXPECT_EQ(rejecting.message_handler()->info.msg_type, "Frame");
    EXPECT_EQ(accepting.message_handler()->info.topic_name, "camera");
    int releases = 0;
    rejecting.TriggerMessage(releases);
    accepting.TriggerMessage(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_EQ(releases, 2);
    dispatcher.Shutdown();
    EXPECT_TRUE(rejecting.shutdown_saw_valid_handler());
    EXPECT_TRUE(accepting.shutdown_saw_valid_handler());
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
    EXPECT_EQ(driver.subscription()->stop_calls, 1);
    driver.TriggerLoaned(releases);
    EXPECT_EQ(callbackCalls, 1);
    EXPECT_TRUE(handle->Close(std::chrono::milliseconds(1)));
    EXPECT_EQ(driver.subscription()->close_calls, 1);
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
    EXPECT_EQ(driver.subscription()->stop_calls, 1);
    EXPECT_EQ(releases, 1);
}

TEST_F(TransactionalSubscription, RetainedStopReturnsWhileCallbackIsBlocked)
{
    using namespace std::chrono_literals;
    TransportCatalog catalog;
    TransportDriverDispatcher dispatcher;
    ResidualCallbackDriver driver("retained", false, false);
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"retained"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&driver)});
    dispatcher.Initialize();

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
    auto handle = dispatcher.AttachLoanedRetained(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                                  .module_name = "module",
                                                                                  .topic_name = "camera",
                                                                                  .msg_type_support = &typeSupport,
                                                                                  .callback = callback.NativeHandle()},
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
    EXPECT_EQ(driver.subscription()->stop_calls, 1);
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
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetSubTopicsDriversRules({{".*", {"retained"}}});
    dispatcher.RegisterTransportDriver(
        &driver, TransportDriverCapabilitiesV1{.retained_loan_v1 = static_cast<RetainedLoanCapabilityV1*>(&driver)});
    dispatcher.Initialize();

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
    auto handle = dispatcher.AttachLoanedRetained(MessageHandlerAccessInfoWrapper{.pkg_path = "pkg",
                                                                                  .module_name = "module",
                                                                                  .topic_name = "camera",
                                                                                  .msg_type_support = &typeSupport,
                                                                                  .callback = callback.NativeHandle()},
                                                  RetainedLoanOptions{1});
    ASSERT_NE(handle, nullptr);
    driver.subscription()->close = [](std::chrono::milliseconds timeout) {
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
    EXPECT_EQ(driver.subscription()->close_calls, 1);
    EXPECT_EQ(driver.subscription()->last_close_timeout, timeout);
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
    ASSERT_NE(s.driver.message_handler(), nullptr);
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
    ASSERT_NE(s.driver.message_handler(), nullptr);
    TransportInfo info;
    MessageFrame frame{.info = info};
    int releases = 0;
    EXPECT_NO_THROW(s.driver.message_handler()->callback(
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
