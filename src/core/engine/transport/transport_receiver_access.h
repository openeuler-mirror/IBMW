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

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "c/transport/transport_handle_base.h"
#include "cpp/util/string.h"
#include "engine/transport/loaned_sample_handle.h"
#include "engine/transport/transport_driver_dispatcher.h"

namespace ibmw::runtime::core::transport {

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

} // namespace ibmw::runtime::core::transport
