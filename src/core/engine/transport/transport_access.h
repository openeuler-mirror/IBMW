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

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "c/transport/transport_handle_base.h"
#include "cpp/util/string.h"
#include "engine/transport/loaned_sample_handle.h"
#include "engine/transport/transport_driver_dispatcher.h"
#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::runtime::core::transport {

// Phase 7 §7.3 §K-3.5: ABI bridge for the loan fast lane.
// The C ABI exposes ibmw_loaned_sample_handle_t which is a POD mirror
// of LoanedSampleHandle. We pass handles across the C boundary by
// reinterpret_cast on a pointer rather than field-by-field copy, so the
// two struct layouts MUST match exactly. These static_asserts catch any
// drift at compile time.
static_assert(sizeof(ibmw_loaned_sample_handle_t) == sizeof(LoanedSampleHandle),
              "ibmw_loaned_sample_handle_t / LoanedSampleHandle size mismatch");
static_assert(alignof(ibmw_loaned_sample_handle_t) == alignof(LoanedSampleHandle),
              "ibmw_loaned_sample_handle_t / LoanedSampleHandle align mismatch");
static_assert(offsetof(ibmw_loaned_sample_handle_t, user_payload_ptr) == offsetof(LoanedSampleHandle, user_payload_ptr),
              "user_payload_ptr offset mismatch");
static_assert(offsetof(ibmw_loaned_sample_handle_t, user_payload_size) ==
                  offsetof(LoanedSampleHandle, user_payload_size),
              "user_payload_size offset mismatch");
static_assert(offsetof(ibmw_loaned_sample_handle_t, mode) == offsetof(LoanedSampleHandle, mode),
              "mode offset mismatch");
static_assert(offsetof(ibmw_loaned_sample_handle_t, driver_token) == offsetof(LoanedSampleHandle, driver_token),
              "driver_token offset mismatch");
static_assert(offsetof(ibmw_loaned_sample_handle_t, source_driver) == offsetof(LoanedSampleHandle, source_driver),
              "source_driver offset mismatch");
static_assert(static_cast<uint8_t>(LoanMode::kPodOnly) == IBMW_LOAN_MODE_POD_ONLY, "LoanMode::kPodOnly value drift");
static_assert(static_cast<uint8_t>(LoanMode::kCtxMetaThenPayload) == IBMW_LOAN_MODE_CTX_META_THEN_PAYLOAD,
              "LoanMode::kCtxMetaThenPayload value drift");
static_assert(static_cast<uint8_t>(LoanMode::kCtxMetaThenPayloadUnreported) ==
                  IBMW_LOAN_MODE_INTERNAL_CTX_META_UNREPORTED,
              "LoanMode::kCtxMetaThenPayloadUnreported value drift");

class SenderAccess {
public:
    SenderAccess(std::string_view pkgPath, std::string_view moduleName, std::string_view topicName,
                 ibmw::common::util::LoggerWrapper& logger, TransportDriverDispatcher& transportDriverBus,
                 const std::unordered_set<std::string>& passedContextMetaKeys)
        : pkg_path_(pkgPath),
          module_name_(moduleName),
          topic_name_(topicName),
          logger_(logger),
          transport_driver_dispatcher_(transportDriverBus),
          passed_context_meta_keys_(passedContextMetaKeys),
          base_(GenBase(this))
    {}
    ~SenderAccess() = default;

    SenderAccess(const SenderAccess&) = delete;
    SenderAccess& operator=(const SenderAccess&) = delete;

    const ibmw_transport_sender_base_t* NativeHandle() const { return &base_; }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return logger_; }

    // Exceptions swallowed at the C ABI entries of this sender (COMM-039).
    uint64_t AbiExceptionCount() const noexcept { return abi_exception_count_.load(std::memory_order_relaxed); }

private:
    // Called from a catch block: counts the exception and logs it at most once
    // per second for this sender.
    void ReportAbiException(const char* entry) noexcept
    {
        abi_exception_count_.fetch_add(1, std::memory_order_relaxed);
        const int64_t nowMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        int64_t next = next_report_ms_.load(std::memory_order_relaxed);
        if (nowMs < next || !next_report_ms_.compare_exchange_strong(next, nowMs + 1000, std::memory_order_relaxed)) {
            return;
        }
        try {
            std::string what = "unknown exception";
            try {
                throw;
            } catch (const std::exception& e) {
                what = e.what();
            } catch (...) {
                // Not a std::exception: keep the generic description.
            }
            MW_LOG(logger_, ibmw::common::util::kLogLevelError,
                   "Sender of topic '{}' (module '{}', pkg path '{}') threw in '{}': {} ({} so far).", topic_name_,
                   module_name_, pkg_path_, entry, what, abi_exception_count_.load(std::memory_order_relaxed));
        } catch (...) {
            // Error reporting must not throw across the C ABI.
        }
    }

    bool RegisterSendType(const ibmw_type_support_base_t* msgTypeSupport)
    {
        return transport_driver_dispatcher_.RegisterSendType(
            RegisterSendTypeAccessInfoWrapper{.pkg_path = pkg_path_,
                                              .module_name = module_name_,
                                              .topic_name = topic_name_,
                                              .msg_type_support = msgTypeSupport});
    }

    void Send(ibmw_string_view_t msgType, const ibmw_transport_context_base_t* ctxPtr, const void* msgPtr)
    {
        transport_driver_dispatcher_.Send(SendAccessInfoWrapper{.pkg_path = pkg_path_,
                                                                .module_name = module_name_,
                                                                .topic_name = topic_name_,
                                                                .msg_type = msgType,
                                                                .ctx_ptr = ctxPtr,
                                                                .msg_ptr = msgPtr});
    }

    bool RegisterLoanedPodTopic(ibmw_string_view_t msgType, size_t initialSizeHint, size_t alignment)
    {
        return transport_driver_dispatcher_.RegisterLoanedPodTopic(
            RegisterLoanedPodAccessInfoWrapper{.pkg_path = pkg_path_,
                                               .module_name = module_name_,
                                               .topic_name = topic_name_,
                                               .msg_type = msgType,
                                               .initial_size_hint = initialSizeHint,
                                               .alignment = alignment});
    }

    void MergeSubscribeContextToPublishContext(const ibmw_transport_context_base_t* subscribeCtxPtr,
                                               const ibmw_transport_context_base_t* publishCtxPtr)
    {
        ibmw::transport::ContextRef subscribeCtxRef(subscribeCtxPtr);
        ibmw::transport::ContextRef publishCtxRef(publishCtxPtr);

        if (subscribeCtxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT ||
            publishCtxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_PUBLISHER_CONTEXT) [[unlikely]] {
            MW_WARN("Invalid context type!");
            return;
        }

        for (const auto& key : passed_context_meta_keys_) {
            auto val = subscribeCtxRef.GetMetaValue(key);
            if (!val.empty()) {
                publishCtxRef.SetMetaValue(key, val);
            }
        }
    }

    // Phase 7 §7.3 §K-3.5: loan fast lane C++ shims. They translate the
    // C ABI calls into LoanAccessInfoWrapper / LoanedSampleHandle and
    // forward to the dispatcher. The handle is reinterpret_cast across
    // the boundary; static_asserts at the top of this header guarantee
    // layout equivalence.
    void Loan(ibmw_string_view_t msgType, size_t requestedSize, ibmw_loan_mode_t mode,
              ibmw_loaned_sample_handle_t* outHandle)
    {
        auto handle = transport_driver_dispatcher_.Loan(LoanAccessInfoWrapper{.pkg_path = pkg_path_,
                                                                              .module_name = module_name_,
                                                                              .topic_name = topic_name_,
                                                                              .msg_type = msgType,
                                                                              .requested_size = requestedSize,
                                                                              .mode = static_cast<LoanMode>(mode)});
        *reinterpret_cast<LoanedSampleHandle*>(outHandle) = handle;
    }

    void PublishLoaned(ibmw_loaned_sample_handle_t* handle)
    {
        transport_driver_dispatcher_.PublishLoaned(*reinterpret_cast<LoanedSampleHandle*>(handle));
    }

    void ReleaseLoaned(ibmw_loaned_sample_handle_t* handle)
    {
        transport_driver_dispatcher_.ReleaseLoaned(*reinterpret_cast<LoanedSampleHandle*>(handle));
    }

    static ibmw_transport_sender_base_t GenBase(void* ctx)
    {
        return ibmw_transport_sender_base_t{
            .struct_size = sizeof(ibmw_transport_sender_base_t),
            .register_send_type = [](void* ctx, const ibmw_type_support_base_t* msgTypeSupport) -> bool {
                if (ctx == nullptr) {
                    return false;
                }
                try {
                    return static_cast<SenderAccess*>(ctx)->RegisterSendType(msgTypeSupport);
                } catch (...) {
                    static_cast<SenderAccess*>(ctx)->ReportAbiException("register_send_type");
                    return false;
                }
            },
            .send =
                [](void* ctx, ibmw_string_view_t msgType, const ibmw_transport_context_base_t* ctxPtr,
                   const void* msgPtr) {
                    if (ctx == nullptr) {
                        return;
                    }
                    try {
                        static_cast<SenderAccess*>(ctx)->Send(msgType, ctxPtr, msgPtr);
                    } catch (...) {
                        static_cast<SenderAccess*>(ctx)->ReportAbiException("send");
                    }
                },
            .get_topic = [](void* ctx) -> ibmw_string_view_t {
                if (ctx == nullptr) {
                    return {};
                }
                try {
                    return ibmw::util::ToIbmwStringView(static_cast<SenderAccess*>(ctx)->topic_name_);
                } catch (...) {
                    static_cast<SenderAccess*>(ctx)->ReportAbiException("get_topic");
                    return {};
                }
            },
            .merge_subscribe_context_to_publish_context =
                [](void* ctx,                                            //
                   const ibmw_transport_context_base_t* subscribeCtxPtr, //
                   const ibmw_transport_context_base_t* publishCtxPtr) { //
                    if (ctx == nullptr) {
                        return;
                    }
                    try {
                        static_cast<SenderAccess*>(ctx)->MergeSubscribeContextToPublishContext(subscribeCtxPtr,
                                                                                               publishCtxPtr);
                    } catch (...) {
                        static_cast<SenderAccess*>(ctx)->ReportAbiException(
                            "merge_subscribe_context_to_publish_context");
                    }
                },
            .loan =
                [](void* ctx, ibmw_string_view_t msgType, size_t requestedSize, ibmw_loan_mode_t mode,
                   ibmw_loaned_sample_handle_t* outHandle) {
                    if (outHandle == nullptr) {
                        return;
                    }
                    *outHandle = {};
                    if (ctx == nullptr) {
                        return;
                    }
                    try {
                        static_cast<SenderAccess*>(ctx)->Loan(msgType, requestedSize, mode, outHandle);
                    } catch (...) {
                        static_cast<SenderAccess*>(ctx)->ReportAbiException("loan");
                    }
                },
            .publish_loaned =
                [](void* ctx, ibmw_loaned_sample_handle_t* handle) {
                    if (ctx == nullptr) {
                        return;
                    }
                    try {
                        static_cast<SenderAccess*>(ctx)->PublishLoaned(handle);
                    } catch (...) {
                        static_cast<SenderAccess*>(ctx)->ReportAbiException("publish_loaned");
                    }
                },
            .release_loaned =
                [](void* ctx, ibmw_loaned_sample_handle_t* handle) {
                    if (ctx == nullptr) {
                        return;
                    }
                    try {
                        static_cast<SenderAccess*>(ctx)->ReleaseLoaned(handle);
                    } catch (...) {
                        static_cast<SenderAccess*>(ctx)->ReportAbiException("release_loaned");
                    }
                },
            .ctx = ctx,
            .register_loaned_pod_topic = [](void* ctx, ibmw_string_view_t msgType, size_t initialSizeHint,
                                            size_t alignment) -> bool {
                if (ctx == nullptr) {
                    return false;
                }
                try {
                    return static_cast<SenderAccess*>(ctx)->RegisterLoanedPodTopic(msgType, initialSizeHint, alignment);
                } catch (...) {
                    static_cast<SenderAccess*>(ctx)->ReportAbiException("register_loaned_pod_topic");
                    return false;
                }
            }};
    }

private:
    const std::string pkg_path_;
    const std::string module_name_;
    const std::string topic_name_;

    ibmw::common::util::LoggerWrapper& logger_;

    TransportDriverDispatcher& transport_driver_dispatcher_;

    const std::unordered_set<std::string>& passed_context_meta_keys_;

    std::atomic<uint64_t> abi_exception_count_{0};
    std::atomic<int64_t> next_report_ms_{0};

    const ibmw_transport_sender_base_t base_;
};

class ReceiverAccess {
public:
    ReceiverAccess(std::string_view pkgPath, std::string_view moduleName, std::string_view topicName,
                   TransportDriverDispatcher& transportDriverBus)
        : pkg_path_(pkgPath),
          module_name_(moduleName),
          topic_name_(topicName),
          transport_driver_dispatcher_(transportDriverBus),
          base_(GenBase(this))
    {}
    ~ReceiverAccess() = default;

    ReceiverAccess(const ReceiverAccess&) = delete;
    ReceiverAccess& operator=(const ReceiverAccess&) = delete;

    const ibmw_transport_receiver_base_t* NativeHandle() const { return &base_; }

private:
    bool OnMessage(const ibmw_type_support_base_t* msgTypeSupport, ibmw_function_base_t* callback)
    {
        return transport_driver_dispatcher_.OnMessage(
            MessageHandlerAccessInfoWrapper{.pkg_path = pkg_path_,
                                            .module_name = module_name_,
                                            .topic_name = topic_name_,
                                            .msg_type_support = msgTypeSupport,
                                            .callback = callback});
    }

    // Phase 7 §7.3 §U: receiver-side zero-copy fast lane. Mirrors
    // SenderAccess loan dispatch; iterates drivers first-success-wins via
    // the dispatcher and returns false if no driver supports zero-copy
    // receive for this topic+type.
    bool AttachLoaned(const ibmw_type_support_base_t* msgTypeSupport, ibmw_function_base_t* callback)
    {
        return transport_driver_dispatcher_.AttachLoaned(
            MessageHandlerAccessInfoWrapper{.pkg_path = pkg_path_,
                                            .module_name = module_name_,
                                            .topic_name = topic_name_,
                                            .msg_type_support = msgTypeSupport,
                                            .callback = callback});
    }

    class SubscriptionBase {
    public:
        explicit SubscriptionBase(std::unique_ptr<LoanedSubscriptionHandle> subscription)
            : subscription_(std::move(subscription)), base_(GenBase(this))
        {}

        ibmw_loaned_subscription_base_t* NativeHandle() noexcept { return &base_; }

    private:
        static ibmw_loaned_subscription_base_t GenBase(void* ctx)
        {
            return ibmw_loaned_subscription_base_t{
                .stop =
                    [](void* ctx) {
                        try {
                            static_cast<SubscriptionBase*>(ctx)->subscription_->Stop();
                        } catch (...) {
                            // Exceptions must not cross the C ABI; stopping is best effort.
                        }
                    },
                .close = [](void* ctx, uint64_t timeoutMs) -> bool {
                    try {
                        return static_cast<SubscriptionBase*>(ctx)->subscription_->Close(
                            std::chrono::milliseconds(timeoutMs));
                    } catch (...) {
                        return false;
                    }
                },
                .destroy =
                    [](void* ctx) {
                        auto* self = static_cast<SubscriptionBase*>(ctx);
                        try {
                            self->subscription_->Stop();
                            self->subscription_->Close(std::chrono::milliseconds(0));
                        } catch (...) {
                            // Exceptions must not cross the C ABI; the handle is destroyed anyway.
                        }
                        delete self;
                    },
                .ctx = ctx};
        }

        std::unique_ptr<LoanedSubscriptionHandle> subscription_;
        ibmw_loaned_subscription_base_t base_;
    };

    bool AttachLoanedRetained(const ibmw_type_support_base_t* msgTypeSupport, ibmw_function_base_t* callback,
                              ibmw_retained_loan_options_t options, ibmw_loaned_subscription_base_t** outSubscription)
    {
        if (options.max_outstanding == 0 || outSubscription == nullptr) {
            return false;
        }
        *outSubscription = nullptr;

        auto subscription = transport_driver_dispatcher_.AttachLoanedRetained(
            MessageHandlerAccessInfoWrapper{.pkg_path = pkg_path_,
                                            .module_name = module_name_,
                                            .topic_name = topic_name_,
                                            .msg_type_support = msgTypeSupport,
                                            .callback = callback},
            RetainedLoanOptions{options.max_outstanding});
        if (!subscription) {
            return false;
        }

        auto* base = new SubscriptionBase(std::move(subscription));
        *outSubscription = base->NativeHandle();
        return true;
    }

    static ibmw_transport_receiver_base_t GenBase(void* ctx)
    {
        return ibmw_transport_receiver_base_t{
            .struct_size = sizeof(ibmw_transport_receiver_base_t),
            .on_message = [](void* ctx, const ibmw_type_support_base_t* msgTypeSupport,
                             ibmw_function_base_t* callback) -> bool {
                try {
                    return static_cast<ReceiverAccess*>(ctx)->OnMessage(msgTypeSupport, callback);
                } catch (...) {
                    return false;
                }
            },
            .attach_loaned = [](void* ctx, const ibmw_type_support_base_t* msgTypeSupport,
                                ibmw_function_base_t* callback) -> bool {
                try {
                    return static_cast<ReceiverAccess*>(ctx)->AttachLoaned(msgTypeSupport, callback);
                } catch (...) {
                    return false;
                }
            },
            .get_topic = [](void* ctx) -> ibmw_string_view_t {
                try {
                    return ibmw::util::ToIbmwStringView(static_cast<ReceiverAccess*>(ctx)->topic_name_);
                } catch (...) {
                    return {};
                }
            },
            .ctx = ctx,
            .attach_loaned_retained = [](void* ctx, const ibmw_type_support_base_t* msgTypeSupport,
                                         ibmw_function_base_t* callback, ibmw_retained_loan_options_t options,
                                         ibmw_loaned_subscription_base_t** outSubscription) -> bool {
                if (outSubscription != nullptr) {
                    *outSubscription = nullptr;
                }
                try {
                    return static_cast<ReceiverAccess*>(ctx)->AttachLoanedRetained(msgTypeSupport, callback, options,
                                                                                   outSubscription);
                } catch (...) {
                    return false;
                }
            }};
    }

private:
    const std::string pkg_path_;
    const std::string module_name_;
    const std::string topic_name_;

    TransportDriverDispatcher& transport_driver_dispatcher_;

    const ibmw_transport_receiver_base_t base_;
};

class TransportAccess {
public:
    using SenderAccessMap =
        std::unordered_map<std::string, std::unique_ptr<SenderAccess>, ibmw::common::util::StringHash, std::equal_to<>>;

    using ReceiverAccessMap = std::unordered_map<std::string, std::unique_ptr<ReceiverAccess>,
                                                 ibmw::common::util::StringHash, std::equal_to<>>;

    TransportAccess(std::string_view pkgPath, std::string_view moduleName, ibmw::common::util::LoggerWrapper& logger,
                    TransportDriverDispatcher& transportDriverBus,
                    const std::unordered_set<std::string>& passedContextMetaKeys, std::atomic_bool& startFlag,
                    SenderAccessMap& publisherAccessMap, ReceiverAccessMap& subscriberAccessMap)
        : pkg_path_(pkgPath),
          module_name_(moduleName),
          logger_(logger),
          transport_driver_dispatcher_(transportDriverBus),
          passed_context_meta_keys_(passedContextMetaKeys),
          start_flag_(startFlag),
          publisher_access_map_(publisherAccessMap),
          subscriber_access_map_(subscriberAccessMap),
          base_(GenBase(this))
    {}

    ~TransportAccess() = default;

    TransportAccess(const TransportAccess&) = delete;
    TransportAccess& operator=(const TransportAccess&) = delete;

    const ibmw_transport_handle_base_t* NativeHandle() const { return &base_; }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return logger_; }

private:
    const ibmw_transport_sender_base_t* GetPublisher(ibmw_string_view_t inputTopic)
    {
        auto topic = ibmw::util::ToStdStringView(inputTopic);

        auto findItr = publisher_access_map_.find(topic);
        if (findItr != publisher_access_map_.end()) {
            return findItr->second->NativeHandle();
        }

        if (start_flag_.load()) {
            MW_WARN("Can not get new publisher for topic '{}' after start.", topic);
            return nullptr;
        }

        auto emplaceRet = publisher_access_map_.emplace(
            topic, std::make_unique<SenderAccess>(pkg_path_, module_name_, topic, logger_, transport_driver_dispatcher_,
                                                  passed_context_meta_keys_));

        return emplaceRet.first->second->NativeHandle();
    }

    const ibmw_transport_receiver_base_t* GetSubscriber(ibmw_string_view_t inputTopic)
    {
        auto topic = ibmw::util::ToStdStringView(inputTopic);

        auto findItr = subscriber_access_map_.find(topic);
        if (findItr != subscriber_access_map_.end()) {
            return findItr->second->NativeHandle();
        }

        if (start_flag_.load()) {
            MW_WARN("Can not get new subscriber for topic '{}' after start.", topic);
            return nullptr;
        }

        auto emplaceRet = subscriber_access_map_.emplace(
            topic, std::make_unique<ReceiverAccess>(pkg_path_, module_name_, topic, transport_driver_dispatcher_));

        return emplaceRet.first->second->NativeHandle();
    }

    void MergeSubscribeContextToPublishContext(const ibmw_transport_context_base_t* subscribeCtxPtr,
                                               const ibmw_transport_context_base_t* publishCtxPtr)
    {
        ibmw::transport::ContextRef subscribeCtxRef(subscribeCtxPtr);
        ibmw::transport::ContextRef publishCtxRef(publishCtxPtr);

        if (subscribeCtxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT ||
            publishCtxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_PUBLISHER_CONTEXT) [[unlikely]] {
            MW_WARN("Invalid context type!");
            return;
        }

        for (const auto& key : passed_context_meta_keys_) {
            auto val = subscribeCtxRef.GetMetaValue(key);
            if (!val.empty()) {
                publishCtxRef.SetMetaValue(key, val);
            }
        }
    }

    static ibmw_transport_handle_base_t GenBase(void* ctx)
    {
        return ibmw_transport_handle_base_t{
            .struct_size = sizeof(ibmw_transport_handle_base_t),
            .get_sender = [](void* ctx, ibmw_string_view_t topic) -> const ibmw_transport_sender_base_t* {
                try {
                    return static_cast<TransportAccess*>(ctx)->GetPublisher(topic);
                } catch (...) {
                    return nullptr;
                }
            },
            .get_receiver = [](void* ctx, ibmw_string_view_t topic) -> const ibmw_transport_receiver_base_t* {
                try {
                    return static_cast<TransportAccess*>(ctx)->GetSubscriber(topic);
                } catch (...) {
                    return nullptr;
                }
            },
            .merge_subscribe_context_to_publish_context =
                [](void* ctx,                                            //
                   const ibmw_transport_context_base_t* subscribeCtxPtr, //
                   const ibmw_transport_context_base_t* publishCtxPtr) { //
                    try {
                        static_cast<TransportAccess*>(ctx)->MergeSubscribeContextToPublishContext(subscribeCtxPtr,
                                                                                                  publishCtxPtr);
                    } catch (...) {
                        // Exceptions must not cross the C ABI; the publish context stays unmerged.
                    }
                },
            .ctx = ctx};
    }

private:
    const std::string pkg_path_;
    const std::string module_name_;

    ibmw::common::util::LoggerWrapper& logger_;

    TransportDriverDispatcher& transport_driver_dispatcher_;

    const std::unordered_set<std::string>& passed_context_meta_keys_;

    std::atomic_bool& start_flag_;
    SenderAccessMap& publisher_access_map_;
    ReceiverAccessMap& subscriber_access_map_;

    const ibmw_transport_handle_base_t base_;
};

} // namespace ibmw::runtime::core::transport
