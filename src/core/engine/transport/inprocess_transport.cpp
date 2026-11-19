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

#include "engine/transport/inprocess_transport.h"
#include "engine/transport/transport_driver_tools.h"

#include <chrono>
#include <memory>
#include <optional>
#include <thread>

namespace YAML {
template <>
struct convert<ibmw::runtime::core::transport::InProcessTransport::Options> {
    using Options = ibmw::runtime::core::transport::InProcessTransport::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["subscriber_use_inline_executor"] = rhs.subscriber_use_inline_executor;
        if (!rhs.subscriber_use_inline_executor) {
            node["subscriber_executor"] = rhs.subscriber_executor;
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        // Both keys are optional and keep their defaults when absent.
        if (node["subscriber_use_inline_executor"]) {
            rhs.subscriber_use_inline_executor = node["subscriber_use_inline_executor"].as<bool>();
        }
        if (node["subscriber_executor"]) {
            rhs.subscriber_executor = node["subscriber_executor"].as<std::string>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::transport {

namespace {

// Copying a message with the subscriber package's type support is only sound
// when both packages provably share the implementation; msg_type names alone
// do not guarantee an identical layout (COMM-007).
bool SameCopyImplementation(const ibmw::util::TypeSupportRef& pub, const ibmw::util::TypeSupportRef& sub)
{
    const auto* p = pub.NativeHandle();
    const auto* s = sub.NativeHandle();
    if (p == s) {
        return true;
    }
    if (p == nullptr || s == nullptr) {
        return false;
    }
    if (p->copy == s->copy && p->ctx == s->ctx) {
        return true;
    }
    if (p->custom_type_support_ptr == nullptr || s->custom_type_support_ptr == nullptr) {
        return false;
    }
    const void* pCustom = p->custom_type_support_ptr(p->ctx);
    return pCustom != nullptr && pCustom == s->custom_type_support_ptr(s->ctx);
}

// The package Context for its last subscriber, a copy for the others (COMM-037).
std::shared_ptr<ibmw::transport::Context> SubscriberContext(const std::shared_ptr<ibmw::transport::Context>& pkgCtxPtr,
                                                            bool last)
{
    return last ? pkgCtxPtr : std::make_shared<ibmw::transport::Context>(*pkgCtxPtr);
}

constexpr auto kShutdownDrainTimeout = std::chrono::seconds(5);

} // namespace

void InProcessTransport::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Local transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    if (!options_.subscriber_use_inline_executor) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

        subscribe_executor_ref_ = get_executor_func_(options_.subscriber_executor);

        MW_REQUIRE(subscribe_executor_ref_, "Invalid local subscriber executor '{}'.", options_.subscriber_executor);
    }

    optionsNode = options_;
}

void InProcessTransport::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

InProcessTransport::~InProcessTransport()
{
    if (inflight_->value.load(std::memory_order_acquire) == 0) {
        delete inflight_;
    }
    // Otherwise discarded delivery tasks may still release their token: the
    // small counter block is deliberately leaked (already reported by
    // DrainInflight()).
}

void InProcessTransport::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    if (subscribe_executor_ref_) {
        DrainInflight();
    }

    // subscribe_index_map_ is immutable after Start() and is read by Send()
    // before it takes its in-flight token, so it is only released with the
    // driver itself.

    get_executor_func_ = nullptr;
}

void InProcessTransport::DrainInflight()
{
    if (subscribe_executor_ref_.IsInCurrentExecutor()) {
        MW_WARN(
            "Local transport shut down from its subscriber executor; queued "
            "deliveries are not drained.");
        return;
    }
    // Pairs with the seq_cst increment in Send(): either Send() observes
    // kShutdown, or this load observes its increment.
    if (inflight_->value.load(std::memory_order_seq_cst) == 0) {
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + kShutdownDrainTimeout;
    while (inflight_->value.load(std::memory_order_acquire) != 0) {
        if (std::chrono::steady_clock::now() >= deadline) {
            MW_ERROR(
                "Local transport shutdown timed out with {} delivery(ies) "
                "still pending on executor '{}'.",
                inflight_->value.load(std::memory_order_relaxed), options_.subscriber_executor);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void InProcessTransport::ReportIncompatibleCopy(const TransportInfo& pubInfo, std::string_view subPkgPath) noexcept
{
    try {
        std::string key = pubInfo.topic_name + '\n' + pubInfo.pkg_path + '\n' + std::string(subPkgPath);
        {
            std::lock_guard lock(incompatible_copy_mutex_);
            if (!incompatible_copy_reported_.insert(std::move(key)).second) {
                return;
            }
        }
        MW_ERROR(
            "Local transport drops '{}' ({}) from pkg '{}' to pkg '{}': the type "
            "supports differ and support no serialization, so a direct copy is "
            "not known to be layout-compatible.",
            pubInfo.topic_name, pubInfo.msg_type, pubInfo.pkg_path, subPkgPath);
    } catch (...) {
        // This function is noexcept; a failed log line is not reported again.
    }
}

bool InProcessTransport::RegisterSendType(const SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Publish type can only be registered when state is 'Init'.");
            return false;
        }

        // Nothing to prepare: Send looks up the subscribers of the topic itself.
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool InProcessTransport::OnMessage(const MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Msg can only be subscribed when state is 'Init'.");
            return false;
        }

        const auto& info = messageHandler.info;

        subscribe_index_map_[info.msg_type][info.topic_name][info.pkg_path].emplace(info.module_name);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void InProcessTransport::Send(MessageFrame& msgWrapper) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            return;
        }

        const auto& pubInfo = msgWrapper.info;

        // Return immediately if there are no subscribers
        auto subscribeIndexMapFindMsgItr = subscribe_index_map_.find(pubInfo.msg_type);
        if (subscribeIndexMapFindMsgItr == subscribe_index_map_.end()) [[unlikely]] {
            return;
        }

        auto subscribeIndexMapFindTopicItr = subscribeIndexMapFindMsgItr->second.find(pubInfo.topic_name);
        if (subscribeIndexMapFindTopicItr == subscribeIndexMapFindMsgItr->second.end()) [[unlikely]] {
            return;
        }

        // Only deliveries need the in-flight token (catalog handlers, executor
        // tasks), so publishing without subscribers stays free of it. The
        // seq_cst increment followed by the state re-check pairs with the
        // exchange + load in Shutdown()/DrainInflight().
        std::optional<InflightToken> sendToken;
        if (subscribe_executor_ref_) {
            sendToken.emplace(*inflight_, std::memory_order_seq_cst);
            if (state_.load() != State::kStart) [[unlikely]] {
                return;
            }
        }

        // Determine the serialization type
        auto serializationType = msgWrapper.ctx_ref.GetSerializationType();
        if (serializationType.empty() && pubInfo.msg_type_support_ref.SerializationTypesSupportedNum() > 0) {
            serializationType = pubInfo.msg_type_support_ref.DefaultSerializationType();
        }

        // Count how many packages will use serialization-based delivery so we can
        // move the serialization_cache to the very last serialization subscriber
        // instead of copying it N times.
        const bool typeSupportsSerialization = pubInfo.msg_type_support_ref.SerializationTypesSupportedNum() > 0;
        size_t serializationPkgRemaining = 0;
        if (typeSupportsSerialization) {
            for (const auto& sp : subscribeIndexMapFindTopicItr->second) {
                if (sp.first != pubInfo.pkg_path) {
                    ++serializationPkgRemaining;
                }
            }
        }

        // Iterate through each pkg
        for (const auto& subscribePkgPathItr : subscribeIndexMapFindTopicItr->second) {
            std::string_view curSubPkgPath = subscribePkgPathItr.first;
            // One package failing (e.g. its serialization throws) must not drop the
            // delivery to the packages after it.
            try {
                const auto* moduleMsgHandlerMapPtr = transport_catalog_ptr_->GetModuleMessageHandlerWrapperMapPtr(
                    pubInfo.msg_type, pubInfo.topic_name, curSubPkgPath);

                if (moduleMsgHandlerMapPtr == nullptr || moduleMsgHandlerMapPtr->empty()) [[unlikely]] {
                    MW_ERROR("Can not find catalog info, pkg_path: {}, topic_name: {}, msg_type: {}", curSubPkgPath,
                             pubInfo.topic_name, pubInfo.msg_type);
                    continue;
                }

                // The creation/destruction methods of the same type should be unified for each module under the same
                // pkg. Select any module's creation/destruction method for this type as the global selection of pkg
                const auto* tplMsgHandlerPtr = moduleMsgHandlerMapPtr->begin()->second;

                auto tplSubInfo = tplMsgHandlerPtr->info;

                // Create context under this pkg. Each module subscriber gets its own
                // Context (COMM-037): a filter may call SetMetaValue, and with
                // subscribe_executor_ref_ the callbacks run concurrently. The last
                // subscriber takes this one, the others a copy made before it is handed
                // out, so a single subscriber costs no extra allocation.
                auto ctxPtr = std::make_shared<ibmw::transport::Context>(
                    ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

                const auto& metaKeys = msgWrapper.ctx_ref.GetMetaKeys();
                for (const auto& item : metaKeys) {
                    ctxPtr->SetMetaValue(item, msgWrapper.ctx_ref.GetMetaValue(item));
                }

                ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

                // Determine whether to use copy or serialization for message delivery.
                // Use copy when: (a) pub and sub are in the same package, OR
                // (b) the type support does not support serialization. Case (b) is
                // only sound when both packages share the copy implementation;
                // otherwise the message is dropped rather than copied with a possibly
                // different layout.
                const bool samePkg = (curSubPkgPath == pubInfo.pkg_path);
                bool useCopy = samePkg || !typeSupportsSerialization;
                if (!samePkg && useCopy &&
                    !SameCopyImplementation(pubInfo.msg_type_support_ref, tplSubInfo.msg_type_support_ref))
                    [[unlikely]] {
                    ReportIncompatibleCopy(pubInfo, curSubPkgPath);
                    continue;
                }

                if (useCopy) {
                    // Copy-based delivery: create a new message and copy data directly.
                    // Only ONE copy per subscribing package — all modules within the same
                    // package share the same message via shared_ptr.

                    // Create sub msg under this pkg (single allocation for all subscribers)
                    std::shared_ptr<void> msgPtr = tplSubInfo.msg_type_support_ref.CreateSharedPtr();

                    CheckMsg(msgWrapper);

                    tplSubInfo.msg_type_support_ref.Copy(msgWrapper.msg_ptr, msgPtr.get());

                    // Call the registered subscribe method.
                    // Note: serialization_cache is intentionally omitted — on the copy
                    // path the subscriber already has a direct msg_ptr and msg_cache_ptr,
                    // so the cache is never consulted by CheckMsg() or downstream code.
                    const size_t handlerCount = moduleMsgHandlerMapPtr->size();
                    size_t handlerIdx = 0;
                    for (const auto& msgHandlerItr : *moduleMsgHandlerMapPtr) {
                        const auto* msgHandlerPtr = msgHandlerItr.second;
                        auto subCtxPtr = SubscriberContext(ctxPtr, ++handlerIdx == handlerCount);

                        // Create MessageFrame under this pkg-module
                        MessageFrame subMsgWrapper{.info = msgHandlerPtr->info,
                                                   .msg_ptr = msgPtr.get(),
                                                   .ctx_ref = subCtxPtr,
                                                   .msg_cache_ptr = msgPtr};

                        if (subscribe_executor_ref_) {
                            subscribe_executor_ref_.Dispatch(
                                [msgHandlerPtr, subCtxPtr, subMsgWrapper{std::move(subMsgWrapper)},
                                 token = InflightToken(*inflight_, std::memory_order_relaxed)]() mutable {
                                    msgHandlerPtr->callback(subMsgWrapper, [subCtxPtr]() {}, nullptr);
                                });
                        } else {
                            msgHandlerPtr->callback(subMsgWrapper, [subCtxPtr]() {}, nullptr);
                        }
                    }
                } else {
                    // Serialization-based delivery: when pub and sub are in different
                    // packages and the type support provides serialization methods.

                    ctxPtr->SetSerializationType(serializationType);

                    // Serialize message on publisher side
                    SerializeMsgWithCache(msgWrapper, serializationType);

                    --serializationPkgRemaining;
                    const bool isLastSerializationPkg = (serializationPkgRemaining == 0);

                    // Call the registered subscribe method.
                    // Optimization: move the serialization_cache to the last subscriber of
                    // the last serialization-package instead of copying for all — saves
                    // (total_subscribers - 1) unordered_map copy operations.
                    const size_t handlerCount = moduleMsgHandlerMapPtr->size();
                    size_t handlerIdx = 0;

                    for (const auto& msgHandlerItr : *moduleMsgHandlerMapPtr) {
                        const auto* msgHandlerPtr = msgHandlerItr.second;
                        ++handlerIdx;
                        const bool isLast = isLastSerializationPkg && (handlerIdx == handlerCount);
                        auto subCtxPtr = SubscriberContext(ctxPtr, handlerIdx == handlerCount);

                        // Create MessageFrame under this pkg-module
                        MessageFrame subMsgWrapper{
                            .info = msgHandlerPtr->info,
                            .msg_ptr = nullptr,
                            .ctx_ref = subCtxPtr,
                            .serialization_cache =
                                isLast ? std::move(msgWrapper.serialization_cache) : msgWrapper.serialization_cache};

                        if (subscribe_executor_ref_) {
                            subscribe_executor_ref_.Dispatch(
                                [msgHandlerPtr, subCtxPtr, subMsgWrapper{std::move(subMsgWrapper)},
                                 token = InflightToken(*inflight_, std::memory_order_relaxed)]() mutable {
                                    msgHandlerPtr->callback(subMsgWrapper, [subCtxPtr]() {}, nullptr);
                                });
                        } else {
                            msgHandlerPtr->callback(subMsgWrapper, [subCtxPtr]() {}, nullptr);
                            // Inline delivery is over: hand the cache back so the drivers
                            // after this one do not serialize again.
                            if (isLast) {
                                msgWrapper.serialization_cache = std::move(subMsgWrapper.serialization_cache);
                            }
                        }
                    }
                }
            } catch (const std::exception& e) {
                MW_ERROR("Deliver msg to pkg '{}' failed, topic_name: {}, msg_type: {}, error: {}", curSubPkgPath,
                         pubInfo.topic_name, pubInfo.msg_type, e.what());
            }
        }
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void InProcessTransport::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_executor_func_ = getExecutorFunc;
}

} // namespace ibmw::runtime::core::transport
