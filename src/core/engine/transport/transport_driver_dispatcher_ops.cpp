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

#include "engine/transport/transport_driver_dispatcher.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "c/transport/transport_context_base.h"
#include "cpp/transport/transport_handle.h"
#include "engine/transport/transport_driver_tools.h"
#include "base/time_util.h"
#include "observability/comm_trace.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace ibmw::runtime::core::transport {

namespace {
#ifdef IBMW_ENABLE_COMM_TRACE
std::vector<internal::CommTraceSendOverlayV1*> ResolveCommTraceSendOverlays(
    const std::vector<TransportDriver*>& drivers)
{
    std::vector<internal::CommTraceSendOverlayV1*> overlays;
    overlays.reserve(drivers.size());
    for (auto* driver : drivers) {
        auto* overlay = dynamic_cast<internal::CommTraceSendOverlayV1*>(driver);
        overlays.push_back(overlay != nullptr && overlay->Descriptor().valid() ? overlay : nullptr);
    }
    return overlays;
}

bool ExactPublishOverlayRequired() noexcept
{
    const char* required = std::getenv("MW_PERF_EXACT_REQUIRED");
    return required != nullptr && std::strcmp(required, "1") == 0;
}

bool ValidateExactPublishOverlay(const std::vector<TransportDriver*>& drivers,
                                 const std::vector<internal::CommTraceSendOverlayV1*>& overlays)
{
    if (!ExactPublishOverlayRequired()) {
        return true;
    }
    return drivers.size() == 1 && overlays.size() == 1 && overlays.front() != nullptr;
}
#endif

// Phase 7 §7.2 C3: avoid std::to_string heap alloc on every Send().
// Numeric meta values (pub_seq, pub_ts) live in fixed digit count so a
// stack buffer of 24 chars covers the full uint64 range. The
// SetMetaValue C op deep-copies the string_view into the Context's meta
// map, so the buffer can safely die when the helper returns.
inline void SetMetaUint64(ibmw::transport::ContextRef& ctxRef, std::string_view key, uint64_t value)
{
    char buf[24];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value);
    ctxRef.SetMetaValue(key, std::string_view(buf, static_cast<size_t>(ptr - buf)));
}

void AppendPodKeyComponent(std::string& key, std::string_view component)
{
    key.append(std::to_string(component.size()));
    key.push_back(':');
    key.append(component);
}

std::string MakePodRegistrationKey(std::string_view msgType, std::string_view topicName, std::string_view pkgPath,
                                   std::string_view moduleName)
{
    // Room for the "<size>:" prefix of each of the four components.
    constexpr size_t lengthPrefixesReserve = 48;
    std::string key;
    key.reserve(msgType.size() + topicName.size() + pkgPath.size() + moduleName.size() + lengthPrefixesReserve);
    AppendPodKeyComponent(key, msgType);
    AppendPodKeyComponent(key, topicName);
    AppendPodKeyComponent(key, pkgPath);
    AppendPodKeyComponent(key, moduleName);
    return key;
}

// shared_ptr deleter for a driver's release callback: runs in a destructor
// (implicitly noexcept), so a missing or throwing release must not escape.
void RunReleaseAndDelete(std::function<void()>* f) noexcept
{
    try {
        if (*f) {
            (*f)();
        }
    } catch (const std::exception& e) {
        // Best effort: a failed write to stderr is not reported further.
        static_cast<void>(std::fprintf(stderr, "IBMW: transport release callback threw: %s\n", e.what()));
    } catch (...) {
        // Best effort: a failed write to stderr is not reported further.
        static_cast<void>(std::fprintf(stderr, "IBMW: transport release callback threw a non-std exception\n"));
    }
    delete f;
}

class MessageCallbackState {
public:
    MessageCallbackState(MessageCallback callback, uint64_t callbackRegistrationId)
        : callback_(std::move(callback)), callback_registration_id_(callbackRegistrationId)
    {}

    uint64_t CallbackRegistrationId() const noexcept { return callback_registration_id_; }

    void Invoke(MessageFrame& message, std::function<void()>&& release,
                const internal::CallbackInvocationEnvelopeV1* envelope)
    {
        MessageCallback callback;
        {
            std::lock_guard lock(mutex_);
            if (enabled_) {
                callback = callback_;
                ++active_;
            }
        }
        if (!callback) {
            if (release) {
                release();
            }
            return;
        }

        struct ActiveCall {
            MessageCallbackState* state;
            ~ActiveCall() { state->CompleteCall(); }
        } activeCall{this};
        callback(message, std::move(release), envelope);
    }

    // Stops new invocations and waits for in-flight ones, so the callback's
    // captures may be released afterwards. Only called on a state created by the
    // same registration call, never from inside its own callback, so waiting
    // cannot self-deadlock and Invoke() needs no reentrancy bookkeeping.
    void Disable()
    {
        std::unique_lock lock(mutex_);
        enabled_ = false;
        callback_ = {};
        active_calls_done_.wait(lock, [this] { return active_ == 0; });
    }

private:
    void CompleteCall()
    {
        std::lock_guard lock(mutex_);
        --active_;
        if (active_ == 0) {
            active_calls_done_.notify_all();
        }
    }

    std::mutex mutex_;
    std::condition_variable active_calls_done_;
    bool enabled_ = true;
    size_t active_ = 0;
    MessageCallback callback_;
    const uint64_t callback_registration_id_;
};

template <typename Callback>
void InvokeFinalMessageCallback(const internal::CallbackInvocationEnvelopeV1* envelope, uint64_t callbackRegistrationId,
                                Callback&& callback)
{
    if (envelope == nullptr || !envelope->valid()) {
        callback();
        return;
    }
    envelope->enter(envelope->context, callbackRegistrationId);
    try {
        callback();
    } catch (...) {
        envelope->exit(envelope->context, 1);
        throw;
    }
    envelope->exit(envelope->context, 0);
}

class LoanedCallbackState
#ifdef IBMW_ENABLE_CORE_METRICS
    : public observability::LoanedReceiveGate
#endif
{
    struct InvocationToken {
        LoanedCallbackState* state;
        InvocationToken* previous;
    };

public:
    explicit LoanedCallbackState(LoanedMessageHandlerCallback callback) : callback_(std::move(callback)) {}
    void SetCallback(LoanedMessageHandlerCallback callback)
    {
        std::lock_guard lock(mutex_);
        callback_ = std::move(callback);
    }
#ifdef IBMW_ENABLE_CORE_METRICS
    void SetMetricSlot(std::shared_ptr<observability::Registry::LoanedReceiveSlot> slot)
    {
        std::lock_guard lock(mutex_);
        metric_slot_ = std::move(slot);
    }
#endif

    void Invoke(const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr, size_t payloadSize,
                std::function<void()>&& release)
    {
        bool invoke = false;
        {
            std::lock_guard lock(mutex_);
            if (enabled_) {
                invoke = static_cast<bool>(callback_);
#ifdef IBMW_ENABLE_CORE_METRICS
                if (metric_slot_) {
                    metric_slot_->callback_entered.fetch_add(1, std::memory_order_relaxed);
                }
#endif
                if (invoke) {
                    ++active_;
                }
            }
        }
        if (!invoke) {
            if (release) {
                release();
            }
            return;
        }

        struct ActiveCall {
            InvocationToken token;
            explicit ActiveCall(LoanedCallbackState* value) : token{value, CurrentInvocation()}
            {
                CurrentInvocation() = &token;
            }
            ~ActiveCall()
            {
                CurrentInvocation() = token.previous;
                token.state->CompleteCall();
            }
        } activeCall(this);
        callback_(ctxPtr, payloadPtr, payloadSize, std::move(release));
    }

    void Disable() noexcept
#ifdef IBMW_ENABLE_CORE_METRICS
        override
#endif
    {
        BeginDisable();
        WaitDisabled();
    }

    void BeginDisable() noexcept
#ifdef IBMW_ENABLE_CORE_METRICS
        override
#endif
    {
        std::lock_guard lock(mutex_);
        enabled_ = false;
    }

    bool WaitDisabledFor(std::chrono::milliseconds timeout) noexcept
    {
        std::unique_lock lock(mutex_);
        // Stop() is allowed from the callback itself. That invocation owns one of
        // active_, so waiting for zero here would self-deadlock; its RAII guard
        // completes the call after Stop() returns.
        const size_t ownDepth = CurrentDepth();
        return active_calls_done_.wait_for(lock, timeout, [this, ownDepth] { return active_ <= ownDepth; });
    }

    void WaitDisabled() noexcept
#ifdef IBMW_ENABLE_CORE_METRICS
        override
#endif
    {
        std::unique_lock lock(mutex_);
        const size_t ownDepth = CurrentDepth();
        active_calls_done_.wait(lock, [this, ownDepth] { return active_ <= ownDepth; });
    }

#ifdef IBMW_ENABLE_CORE_METRICS
    bool IsCurrentInvocation() const noexcept override { return CurrentDepth() != 0; }
#endif

private:
    static InvocationToken*& CurrentInvocation()
    {
        static thread_local InvocationToken* current = nullptr;
        return current;
    }

    size_t CurrentDepth() const noexcept
    {
        size_t depth = 0;
        for (auto* call = CurrentInvocation(); call; call = call->previous) {
            if (call->state == this) {
                ++depth;
            }
        }
        return depth;
    }

    void CompleteCall()
    {
        std::lock_guard lock(mutex_);
        --active_;
        active_calls_done_.notify_all();
    }

    std::mutex mutex_;
    std::condition_variable active_calls_done_;
    bool enabled_ = true;
    size_t active_ = 0;
    LoanedMessageHandlerCallback callback_;
#ifdef IBMW_ENABLE_CORE_METRICS
    std::shared_ptr<observability::Registry::LoanedReceiveSlot> metric_slot_;
#endif
};

#ifdef IBMW_ENABLE_CORE_METRICS
class ReleaseMetricState {
public:
    ReleaseMetricState(std::shared_ptr<observability::Registry::LoanedReceiveSlot> metricSlot,
                       std::function<void()>&& release)
        : metric_slot_(std::move(metricSlot)), release_(std::move(release))
    {}

    void Invoke() noexcept
    {
        if (released_.exchange(true, std::memory_order_relaxed)) {
            return;
        }
        metric_slot_->release_called.fetch_add(1, std::memory_order_relaxed);
        if (release_) {
            release_();
        }
    }

    std::function<void()> TakeRelease() noexcept { return std::move(release_); }

private:
    std::shared_ptr<observability::Registry::LoanedReceiveSlot> metric_slot_;
    std::function<void()> release_;
    std::atomic_bool released_{false};
};

void InvokeWithReleaseMetrics(const std::shared_ptr<LoanedCallbackState>& callbackState,
                              const std::shared_ptr<observability::Registry::LoanedReceiveSlot>& metricSlot,
                              const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr, size_t payloadSize,
                              std::function<void()>&& release) noexcept
{
    if (!metricSlot) {
        callbackState->Invoke(ctxPtr, payloadPtr, payloadSize, std::move(release));
        return;
    }

    std::shared_ptr<ReleaseMetricState> releaseState;
    try {
        releaseState = std::make_shared<ReleaseMetricState>(metricSlot, std::move(release));
        std::function<void()> observedRelease = [releaseState]() noexcept { releaseState->Invoke(); };
        callbackState->Invoke(ctxPtr, payloadPtr, payloadSize, std::move(observedRelease));
    } catch (...) {
        // Observability is fail-open. If either allocation failed, deliver with
        // the original transport release callback and do not suppress the loan.
        if (releaseState) {
            release = releaseState->TakeRelease();
        }
        callbackState->Invoke(ctxPtr, payloadPtr, payloadSize, std::move(release));
    }
}
#endif

class GatedLoanedSubscriptionHandle final : public LoanedSubscriptionHandle {
public:
    GatedLoanedSubscriptionHandle(std::unique_ptr<LoanedSubscriptionHandle> inner,
                                  std::shared_ptr<LoanedCallbackState> callbackState)
        : inner_(std::move(inner)), callback_state_(std::move(callbackState))
    {}

    ~GatedLoanedSubscriptionHandle() override { Stop(); }

    void Stop() noexcept override
    {
        callback_state_->BeginDisable();
        inner_->Stop();
        callback_state_->WaitDisabled();
    }

    bool Close(std::chrono::milliseconds timeout) noexcept override
    {
        callback_state_->BeginDisable();
        const auto started = std::chrono::steady_clock::now();
        const bool closed = inner_->Close(timeout);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        const auto remaining = elapsed >= timeout
                                   ? std::chrono::milliseconds::zero()
                                   : timeout - std::chrono::duration_cast<std::chrono::milliseconds>(elapsed);
        return closed && callback_state_->WaitDisabledFor(remaining);
    }

private:
    std::unique_ptr<LoanedSubscriptionHandle> inner_;
    std::shared_ptr<LoanedCallbackState> callback_state_;
};
} // namespace

uint64_t TransportDriverDispatcher::RegisterPublishTap(PublishTap tap)
{
    if (!tap) {
        return 0;
    }
    std::lock_guard lock(publish_taps_mutex_);
    const uint64_t handle = next_publish_tap_handle_++;
    publish_taps_.emplace(handle, std::make_shared<PublishTapState>(std::move(tap)));
    publish_tap_count_.store(publish_taps_.size(), std::memory_order_release);
    return handle;
}

bool TransportDriverDispatcher::UnregisterPublishTap(uint64_t handle)
{
    if (handle == 0) {
        return false;
    }
    std::shared_ptr<PublishTapState> tapState;
    {
        std::lock_guard lock(publish_taps_mutex_);
        const auto found = publish_taps_.find(handle);
        if (found == publish_taps_.end()) {
            return false;
        }
        tapState = std::move(found->second);
        publish_taps_.erase(found);
        publish_tap_count_.store(publish_taps_.size(), std::memory_order_release);
    }
    DeactivatePublishTap(tapState);
    return true;
}

void TransportDriverDispatcher::DeactivatePublishTap(const std::shared_ptr<PublishTapState>& tapState)
{
    std::unique_lock lock(tapState->mutex);
    tapState->active = false;
    const size_t ownDepth = tapState->CurrentDepth();
    while (!tapState->idle_cv.wait_for(lock, std::chrono::seconds(5),
                                       [&tapState, &ownDepth] { return tapState->in_flight <= ownDepth; })) {
        MW_WARN("Removing a publish tap: still waiting for {} running callback(s).", tapState->in_flight - ownDepth);
    }
}

void TransportDriverDispatcher::InvokePublishTaps(MessageFrame& frame) noexcept
{
    if (publish_tap_count_.load(std::memory_order_acquire) == 0) {
        return;
    }
    std::vector<std::shared_ptr<PublishTapState>> taps;
    {
        std::lock_guard lock(publish_taps_mutex_);
        taps.reserve(publish_taps_.size());
        for (const auto& [handle, tapState] : publish_taps_) {
            static_cast<void>(handle);
            taps.emplace_back(tapState);
        }
    }
    for (const auto& tapState : taps) {
        {
            std::lock_guard lock(tapState->mutex);
            if (!tapState->active) {
                continue;
            }
            ++tapState->in_flight;
        }
        struct ActiveCall {
            PublishTapState::InvocationToken token;
            explicit ActiveCall(PublishTapState* state) : token{state, PublishTapState::CurrentInvocation()}
            {
                PublishTapState::CurrentInvocation() = &token;
            }
            ~ActiveCall()
            {
                PublishTapState::CurrentInvocation() = token.previous;
                std::lock_guard lock(token.state->mutex);
                --token.state->in_flight;
                // Wake unregister waiters after every invocation leaves.  A waiter
                // may be waiting for the count to drop to its own re-entrant depth,
                // not necessarily all the way to zero (another thread may still be
                // inside the tap).
                token.state->idle_cv.notify_all();
            }
        } activeCall(tapState.get());
        try {
            tapState->tap(frame);
        } catch (const std::exception& error) {
            MW_ERROR("Publish tap failed: {}", error.what());
        } catch (...) {
            MW_ERROR("Publish tap failed with an unknown exception.");
        }
    }
}

bool TransportDriverDispatcher::OnMessage(MessageHandlerAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Msg can only be subscribed when state is 'Init'.");
        return false;
    }

    if (wrapper.msg_type_support == nullptr) [[unlikely]] {
        MW_ERROR("Msg type support is null.");
        return false;
    }

    if (wrapper.callback == nullptr) [[unlikely]] {
        MW_ERROR("Callback is null.");
        return false;
    }

    auto topicName = wrapper.topic_name;
    auto msgTypeSupportRef = ibmw::util::TypeSupportRef(wrapper.msg_type_support);
    auto msgType = msgTypeSupportRef.TypeName();

    // create sub wrapper
    auto msgHandlerPtr = std::make_unique<MessageHandlerWrapper>();
    msgHandlerPtr->info = TransportInfo{.msg_type = std::string(msgType),
                                        .topic_name = std::string(topicName),
                                        .pkg_path = std::string(wrapper.pkg_path),
                                        .module_name = std::string(wrapper.module_name),
                                        .index = ++sub_topic_index_,
                                        .msg_type_support_ref = msgTypeSupportRef};

    // create filter
    auto filterNameVec = GetFilterRules(topicName, subscribe_filters_rules_);
    subscribe_filter_bus_ptr_->CreateFilterCollectorIfNotExist(topicName, filterNameVec);

    // set callback
    const auto& filterCollector = subscribe_filter_bus_ptr_->GetFilterCollector(topicName);

    auto subFuncSharedPtr = std::make_shared<ibmw::transport::MessageCallback>(wrapper.callback);
    auto callbackRegistrationId = std::make_shared<uint64_t>(0);

    msgHandlerPtr->callback = [this, &filterCollector, subFuncSharedPtr, callbackRegistrationId](
                                  MessageFrame& msgWrapper, std::function<void()>&& inputReleaseCallback,
                                  const internal::CallbackInvocationEnvelopeV1* envelope) {
        auto releaseCallbackSharedPtr = std::shared_ptr<std::function<void()>>(
            new std::function<void()>(std::move(inputReleaseCallback)), &RunReleaseAndDelete);

        filterCollector.InvokeTransport(
            [this, subFuncPtr = subFuncSharedPtr.get(), releaseCallbackSharedPtr, callbackRegistrationId,
             envelope](MessageFrame& msgWrapper) {
                try {
                    CheckMsg(msgWrapper);

                    ibmw::transport::SubscriberReleaseCallback releaseCallback(
                        [releaseCallbackSharedPtr, msgCachePtr{msgWrapper.msg_cache_ptr}]() {});

                    IBMW_COMM_TRACE_CALLBACK_SCOPE();
                    InvokeFinalMessageCallback(envelope, *callbackRegistrationId,
                                               [&subFuncPtr, &msgWrapper, &releaseCallback] {
                                                   (*subFuncPtr)(msgWrapper.ctx_ref.NativeHandle(), msgWrapper.msg_ptr,
                                                                 releaseCallback.NativeHandle());
                                               });
                } catch (const std::exception& e) {
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    MW_ERROR("Subscriber callback threw a non-std exception.");
                }
            },
            msgWrapper);
    };

    if (transport_catalog_ptr_->ContainsMessageHandler(msgType, topicName, wrapper.pkg_path, wrapper.module_name)) {
        MW_WARN("Msg type '{}' is subscribed repeatedly, topic '{}', module '{}', pkg path '{}'", msgType, topicName,
                wrapper.module_name, wrapper.pkg_path);
        return false;
    }

    auto driverItr = sub_topics_driver_index_map_.find(topicName);
    if (driverItr == sub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, sub_topics_drivers_rules_);
        auto emplaceRet = sub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    if (driverItr->second.empty()) {
        return false;
    }

    if (callback_registration_id_ == std::numeric_limits<uint64_t>::max()) {
        MW_ERROR("Callback registration id space is exhausted.");
        return false;
    }
    msgHandlerPtr->callback_registration_id = ++callback_registration_id_;
    *callbackRegistrationId = msgHandlerPtr->callback_registration_id;

    std::unique_ptr<MessageHandlerWrapper> canonicalHandler;
    std::vector<std::shared_ptr<MessageCallbackState>> callbackStates;
    for (auto& itr : driverItr->second) {
        auto perDriverHandler = std::make_unique<MessageHandlerWrapper>();
        perDriverHandler->info = msgHandlerPtr->info;
        perDriverHandler->require_cache_serialization_types = msgHandlerPtr->require_cache_serialization_types;
        perDriverHandler->callback_registration_id = msgHandlerPtr->callback_registration_id;
        auto callbackState =
            std::make_shared<MessageCallbackState>(msgHandlerPtr->callback, msgHandlerPtr->callback_registration_id);
        callbackStates.emplace_back(callbackState);
        perDriverHandler->callback = [callbackState](MessageFrame& message, std::function<void()>&& release,
                                                     const internal::CallbackInvocationEnvelopeV1* envelope) {
            MW_ASSERT(callbackState->CallbackRegistrationId() != 0, "Callback registration id is not bound.");
            callbackState->Invoke(message, std::move(release), envelope);
        };

        MW_TRACE("Subscribe type '{}' for topic '{}' to driver '{}'.", msgType, topicName, itr->Name());
        if (itr->OnMessage(*perDriverHandler)) {
            if (!canonicalHandler) {
                canonicalHandler = std::move(perDriverHandler);
            } else {
                owned_legacy_message_handler_pool_.emplace_back(std::move(perDriverHandler));
            }
        } else {
            callbackState->Disable();
            owned_legacy_message_handler_pool_.emplace_back(std::move(perDriverHandler));
        }
    }
    if (!canonicalHandler) {
        return false;
    }

    if (!transport_catalog_ptr_->OnMessage(std::move(canonicalHandler))) {
        for (auto& callbackState : callbackStates) {
            callbackState->Disable();
        }
        owned_legacy_message_handler_pool_.emplace_back(std::move(canonicalHandler));
        return false;
    }
    return true;
}

bool TransportDriverDispatcher::RegisterSendType(RegisterSendTypeAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Publish type can only be registered when state is 'Init'.");
        return false;
    }

    if (wrapper.msg_type_support == nullptr) [[unlikely]] {
        MW_ERROR("Msg type support is null.");
        return false;
    }

    auto topicName = wrapper.topic_name;
    auto msgTypeSupportRef = ibmw::util::TypeSupportRef(wrapper.msg_type_support);
    auto msgType = msgTypeSupportRef.TypeName();

    // create pub wrapper
    auto sendTypeWrapperPtr = std::make_unique<SendTypeWrapper>();
    sendTypeWrapperPtr->info = TransportInfo{.msg_type = std::string(msgType),
                                             .topic_name = std::string(topicName),
                                             .pkg_path = std::string(wrapper.pkg_path),
                                             .module_name = std::string(wrapper.module_name),
                                             .index = ++pub_topic_index_,
                                             .msg_type_support_ref = msgTypeSupportRef};

    // initialize publish sequence for this topic (only in Init state)
    auto seqEmplace = pub_topic_seq_map_.try_emplace(std::string(topicName), 0);
    std::atomic<uint64_t>* seqCounterPtr = &seqEmplace.first->second;

    // create filter
    auto filterNameVec = GetFilterRules(topicName, publish_filters_rules_);
    publish_filter_bus_ptr_->CreateFilterCollectorIfNotExist(topicName, filterNameVec);
    const auto* filterCollectorPtr = &publish_filter_bus_ptr_->GetFilterCollector(topicName);

    // resolve drivers for this topic (Phase 7 §7.2 C2: do this before
    // moving wrapper into catalog so we can populate the cached_drivers
    // field on the wrapper itself; the dispatcher's own
    // pub_topics_driver_index_map_ is also kept for legacy lookups but
    // hot-path Send() will read directly from SendTypeWrapper.cached_drivers).
    auto driverItr = pub_topics_driver_index_map_.find(topicName);
    if (driverItr == pub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, pub_topics_drivers_rules_);
        auto emplaceRet = pub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    // Phase 7 §7.2 C2: populate cached pointers before ownership transfer.
    // Driver vector is copied by value so it survives any later rehash of
    // pub_topics_driver_index_map_.
    sendTypeWrapperPtr->cached_drivers = driverItr->second;
#ifdef IBMW_ENABLE_COMM_TRACE
    sendTypeWrapperPtr->cached_send_overlays = ResolveCommTraceSendOverlays(driverItr->second);
    if (!ValidateExactPublishOverlay(driverItr->second, sendTypeWrapperPtr->cached_send_overlays)) {
        MW_ERROR(
            "Exact communication tracing requires one publish driver with a valid "
            "CommTraceSendOverlayV1 for topic '{}'; selected_driver_count={}, valid_overlay_count={}.",
            topicName, driverItr->second.size(),
            std::count_if(sendTypeWrapperPtr->cached_send_overlays.begin(),
                          sendTypeWrapperPtr->cached_send_overlays.end(),
                          [](const auto* overlay) { return overlay != nullptr; }));
        return false;
    }
#endif
    sendTypeWrapperPtr->cached_seq_counter = seqCounterPtr;
    sendTypeWrapperPtr->cached_filter_collector = filterCollectorPtr;

    return CommitSendType(std::move(sendTypeWrapperPtr), driverItr->second);
}

bool TransportDriverDispatcher::RegisterLoanedPodTopic(RegisterLoanedPodAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) {
        MW_ERROR("Loaned POD topics can only be registered when state is 'Init'.");
        return false;
    }
    if (wrapper.initial_size_hint == 0 || wrapper.initial_size_hint > std::numeric_limits<uint32_t>::max() ||
        wrapper.alignment == 0 || wrapper.alignment > std::numeric_limits<uint32_t>::max() ||
        (wrapper.alignment & (wrapper.alignment - 1)) != 0) {
        MW_ERROR("Loaned POD registration requires uint32-compatible size and power-of-two alignment.");
        return false;
    }

#ifdef IBMW_ENABLE_CORE_METRICS
    const void* pendingMetricsRegistration = nullptr;
#endif
    try {
        const auto msgType = util::ToStdStringView(wrapper.msg_type);
        if (msgType.empty()) {
            MW_ERROR("Loaned POD registration requires a nonempty message type.");
            return false;
        }
        const auto key = MakePodRegistrationKey(msgType, wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);
        if (const auto existing = pod_registration_map_.find(key); existing != pod_registration_map_.end()) {
            const auto& registration = *existing->second;
            if (registration.initial_size_hint == wrapper.initial_size_hint &&
                registration.alignment == wrapper.alignment) {
                return true;
            }
            MW_ERROR("Conflicting loaned POD registration for topic '{}' and type '{}'.", wrapper.topic_name, msgType);
            return false;
        }

        auto driverItr = pub_topics_driver_index_map_.find(wrapper.topic_name);
        if (driverItr == pub_topics_driver_index_map_.end()) {
            auto drivers = GetDriversByRules(wrapper.topic_name, pub_topics_drivers_rules_);
            driverItr = pub_topics_driver_index_map_.emplace(wrapper.topic_name, std::move(drivers)).first;
        }

        auto registration = std::make_unique<PodRegistration>();
        registration->info = TransportInfo{.msg_type = std::string(msgType),
                                           .topic_name = std::string(wrapper.topic_name),
                                           .pkg_path = std::string(wrapper.pkg_path),
                                           .module_name = std::string(wrapper.module_name),
                                           .index = pub_topic_index_ + 1};
        registration->initial_size_hint = wrapper.initial_size_hint;
        registration->alignment = wrapper.alignment;
        registration->driver = nullptr;

        for (auto* driver : driverItr->second) {
            const auto capabilities = transport_driver_capabilities_map_.find(driver);
            if (capabilities == transport_driver_capabilities_map_.end() ||
                capabilities->second.loaned_pod_registration_v1 == nullptr) {
                continue;
            }
            if (!capabilities->second.loaned_pod_registration_v1->RegisterLoanedPodTopic(
                    registration->info, wrapper.initial_size_hint, wrapper.alignment)) {
                MW_WARN("Driver '{}' rejected loaned POD registration for topic '{}' and type '{}'.", driver->Name(),
                        wrapper.topic_name, msgType);
                return false;
            }
            registration->driver = driver;
            break;
        }
        if (registration->driver == nullptr) {
            MW_WARN("No publisher driver has the loaned POD registration capability for topic '{}' and type '{}'.",
                    wrapper.topic_name, msgType);
            return false;
        }
#ifdef IBMW_ENABLE_CORE_METRICS
        // Sidecar registration uses the stable heap object identity and completes
        // before Start/Freeze. Rollback below removes the identity if publishing
        // the dispatcher registration fails; Registry slots remain sidecar-owned.
        try {
            (void)observability::CoreMetricsController().RegisterPod(this, registration.get(), wrapper.topic_name,
                                                                     msgType, registration->driver,
                                                                     &registration->cached_metrics);
            pendingMetricsRegistration = registration.get();
        } catch (...) {
            // Observability is fail-open and cannot alter POD registration.
        }
#endif

        // The selected driver's endpoint is already created. If this allocation
        // or insertion throws, it may remain as an unused idempotent endpoint, but
        // no dispatcher registration is visible and Loan() cannot route to it.
#ifdef IBMW_ENABLE_CORE_METRICS
        auto* registrationIdentity = registration.get();
#endif
        const auto insertResult = pod_registration_map_.emplace(key, std::move(registration));
        if (!insertResult.second) {
#ifdef IBMW_ENABLE_CORE_METRICS
            observability::CoreMetricsController().UnregisterPod(this, registrationIdentity);
#endif
            MW_ERROR("Loaned POD registration changed concurrently for topic '{}'.", wrapper.topic_name);
            return false;
        }
        ++pub_topic_index_;
#ifdef IBMW_ENABLE_CORE_METRICS
        pendingMetricsRegistration = nullptr;
#endif
        return true;
    } catch (const std::exception& e) {
#ifdef IBMW_ENABLE_CORE_METRICS
        if (pendingMetricsRegistration) {
            observability::CoreMetricsController().UnregisterPod(this, pendingMetricsRegistration);
        }
#endif
        MW_ERROR("Loaned POD registration failed: {}", e.what());
        return false;
    } catch (...) {
#ifdef IBMW_ENABLE_CORE_METRICS
        if (pendingMetricsRegistration) {
            observability::CoreMetricsController().UnregisterPod(this, pendingMetricsRegistration);
        }
#endif
        MW_ERROR("Loaned POD registration failed with an unknown exception.");
        return false;
    }
}

void TransportDriverDispatcher::Send(SendAccessInfoWrapper&& wrapper)
{
#ifdef IBMW_ENABLE_COMM_TRACE
    const auto publishEnvelope = observability::comm_trace::CapturePublishEnvelope();
#endif
    IBMW_COMM_TRACE_SCOPE(publish_enter, publish_return);
    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("Method can only be called when state is 'Start'.");
        return;
    }

    auto msgType = util::ToStdStringView(wrapper.msg_type);

    ibmw::transport::Context defaultCtx;
    ibmw::transport::ContextRef ctxRef(wrapper.ctx_ptr ? wrapper.ctx_ptr : defaultCtx.NativeHandle());

    // Find the registered publisher type
    const auto* sendTypeWrapperPtr = transport_catalog_ptr_->GetSendTypeWrapperPtr(
        msgType, wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);

    // If publish type is not registered
    if (sendTypeWrapperPtr == nullptr) {
        MW_WARN("Publish type unregistered, msg_type: {}, topic_name: {}, pkg_path: {}, module_name: {}.", msgType,
                wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);
        return;
    }

    // Check ctx. The stack default_ctx is fresh and private to this call; a
    // caller's ctx is claimed atomically so concurrent sends cannot both pass.
    const bool invalidContext =
        wrapper.ctx_ptr != nullptr &&
        (ctxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_PUBLISHER_CONTEXT || !ctxRef.TrySetUsed());
#ifdef IBMW_ENABLE_CORE_METRICS
    {
        std::optional<observability::CachedMetricsReadGuard> metricsGuard;
        if (sendTypeWrapperPtr->cached_metrics_gate) {
            metricsGuard.emplace(sendTypeWrapperPtr->cached_metrics_gate);
        }
        auto* metricSlots = metricsGuard && *metricsGuard ? sendTypeWrapperPtr->cached_metrics : nullptr;
        if (metricSlots) {
            metricSlots->logical->attempted.fetch_add(1, std::memory_order_relaxed);
            if (invalidContext) {
                metricSlots->logical->rejected.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
#endif
    if (invalidContext) {
        MW_WARN("Publish context has been used!");
        return;
    }
    if (wrapper.ctx_ptr == nullptr) {
        defaultCtx.SetUsed();
    }

    // set publish sequence into context (Phase 7 §7.2 C2: cached counter
    // pointer skips per-message map lookup; pointer was populated at
    // RegisterSendType time and is non-null for any wrapper produced by
    // RegisterSendType).
    if (auto* seqCounter = sendTypeWrapperPtr->cached_seq_counter) [[likely]] {
        uint64_t seq = ++(*seqCounter);
        SetMetaUint64(ctxRef, IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ, seq);
    }
    SetMetaUint64(ctxRef, IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP, ibmw::common::util::GetCurTimestampNs());

    // Phase 7 §7.2 C2: cached filter collector + driver vector skip two
    // additional per-message hash lookups (filter_bus and
    // pub_topics_driver_index_map_).
    const auto& filterCollector = *sendTypeWrapperPtr->cached_filter_collector;
    const auto& cachedDrivers = sendTypeWrapperPtr->cached_drivers;
#ifdef IBMW_ENABLE_COMM_TRACE
    const auto& cachedSendOverlays = sendTypeWrapperPtr->cached_send_overlays;
    auto* observedOverlay =
        cachedDrivers.size() == 1 && cachedSendOverlays.size() == 1 ? cachedSendOverlays.front() : nullptr;
#endif

    // Phase 7 §7.2 C4: stack-allocated MessageFrame. InvokeTransport is
    // strictly synchronous (transport_framework_async_filter.h:40-42 calls
    // final_filter_(msg, h) inline) and IceoryxTransportDriver::Send copies
    // payload into shm and returns without retaining ownership, so the
    // frame is safe to live on the caller stack — saves 1 heap allocation
    // (control block + frame) per message.
    MessageFrame frame{.info = sendTypeWrapperPtr->info, .msg_ptr = wrapper.msg_ptr, .ctx_ref = ctxRef};

    // Start publish
    filterCollector.InvokeTransport(
        [this, &cachedDrivers
#ifdef IBMW_ENABLE_COMM_TRACE
         ,
         observedOverlay, publishEnvelope
#endif
#ifdef IBMW_ENABLE_CORE_METRICS
         ,
         sendTypeWrapperPtr
#endif
    ](MessageFrame& msgWrapper) {
            InvokePublishTaps(msgWrapper);
            if (state_.load() != State::kStart) {
                return;
            }
#ifdef IBMW_ENABLE_CORE_METRICS
            std::optional<observability::CachedMetricsReadGuard> metricsGuard;
            if (sendTypeWrapperPtr->cached_metrics_gate) {
                metricsGuard.emplace(sendTypeWrapperPtr->cached_metrics_gate);
            }
            auto* metricSlots = metricsGuard && *metricsGuard ? sendTypeWrapperPtr->cached_metrics : nullptr;
            if (metricSlots == nullptr) {
                for (auto* itr : cachedDrivers) {
                    MW_TRACE("Publish msg '{}' for topic '{}' to transport driver '{}'", msgWrapper.info.msg_type,
                             msgWrapper.info.topic_name, itr->Name());
#ifdef IBMW_ENABLE_COMM_TRACE
                    if (observedOverlay != nullptr && publishEnvelope.valid()) {
                        observedOverlay->SendObserved(msgWrapper, publishEnvelope);
                    } else {
                        itr->Send(msgWrapper);
                    }
#else
                    itr->Send(msgWrapper);
#endif
                }
                return;
            }
#endif
            for (size_t driverIndex = 0; driverIndex < cachedDrivers.size(); ++driverIndex) {
                auto* itr = cachedDrivers[driverIndex];
                MW_TRACE("Publish msg '{}' for topic '{}' to transport driver '{}'", msgWrapper.info.msg_type,
                         msgWrapper.info.topic_name, itr->Name());
#ifdef IBMW_ENABLE_CORE_METRICS
                auto* metricSlot =
                    driverIndex < metricSlots->drivers.size() ? metricSlots->drivers[driverIndex] : nullptr;
                if (metricSlot) {
                    metricSlot->attempted.fetch_add(1, std::memory_order_relaxed);
                }
#endif
#ifdef IBMW_ENABLE_COMM_TRACE
                if (observedOverlay != nullptr && publishEnvelope.valid()) {
                    observedOverlay->SendObserved(msgWrapper, publishEnvelope);
                } else {
                    itr->Send(msgWrapper);
                }
#else
                itr->Send(msgWrapper);
#endif
#ifdef IBMW_ENABLE_CORE_METRICS
                if (metricSlot) {
                    metricSlot->returned.fetch_add(1, std::memory_order_relaxed);
                }
#endif
            }
        },
        frame);
}

bool TransportDriverDispatcher::OnMessage(MessageHandlerWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Msg can only be subscribed when state is 'Init'.");
        return false;
    }

    auto msgHandlerPtr = std::make_unique<MessageHandlerWrapper>(std::move(wrapper));

    std::string_view topicName = msgHandlerPtr->info.topic_name;
    std::string_view msgType = msgHandlerPtr->info.msg_type;

    // create filter
    auto filterNameVec = GetFilterRules(topicName, subscribe_filters_rules_);
    subscribe_filter_bus_ptr_->CreateFilterCollectorIfNotExist(topicName, filterNameVec);

    // set callback
    const auto& filterCollector = subscribe_filter_bus_ptr_->GetFilterCollector(topicName);
    auto callbackRegistrationId = std::make_shared<uint64_t>(0);

    msgHandlerPtr->callback = [this, &filterCollector, callback{std::move(msgHandlerPtr->callback)},
                               callbackRegistrationId](MessageFrame& msgWrapper,
                                                       std::function<void()>&& inputReleaseCallback,
                                                       const internal::CallbackInvocationEnvelopeV1* envelope) {
        auto releaseCallbackSharedPtr = std::shared_ptr<std::function<void()>>(
            new std::function<void()>(std::move(inputReleaseCallback)), &RunReleaseAndDelete);

        filterCollector.InvokeTransport(
            [this, &callback, releaseCallbackSharedPtr, callbackRegistrationId, envelope](MessageFrame& msgWrapper) {
                try {
                    IBMW_COMM_TRACE_CALLBACK_SCOPE();
                    InvokeFinalMessageCallback(
                        envelope, *callbackRegistrationId, [&callback, &msgWrapper, &releaseCallbackSharedPtr] {
                            callback(
                                msgWrapper, [releaseCallbackSharedPtr, msgCachePtr{msgWrapper.msg_cache_ptr}]() {},
                                nullptr);
                        });
                } catch (const std::exception& e) {
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    MW_ERROR("Subscriber callback threw a non-std exception.");
                }
            },
            msgWrapper);
    };

    if (transport_catalog_ptr_->ContainsMessageHandler(msgType, topicName, msgHandlerPtr->info.pkg_path,
                                                       msgHandlerPtr->info.module_name)) {
        MW_WARN("Msg type '{}' is subscribed repeatedly, topic '{}', module '{}', pkg path '{}'", msgType, topicName,
                msgHandlerPtr->info.module_name, msgHandlerPtr->info.pkg_path);
        return false;
    }

    auto driverItr = sub_topics_driver_index_map_.find(topicName);
    if (driverItr == sub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, sub_topics_drivers_rules_);
        auto emplaceRet = sub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    if (driverItr->second.empty()) {
        return false;
    }

    if (callback_registration_id_ == std::numeric_limits<uint64_t>::max()) {
        MW_ERROR("Callback registration id space is exhausted.");
        return false;
    }
    msgHandlerPtr->callback_registration_id = ++callback_registration_id_;
    *callbackRegistrationId = msgHandlerPtr->callback_registration_id;

    std::unique_ptr<MessageHandlerWrapper> canonicalHandler;
    std::vector<std::shared_ptr<MessageCallbackState>> callbackStates;
    for (auto& itr : driverItr->second) {
        auto perDriverHandler = std::make_unique<MessageHandlerWrapper>();
        perDriverHandler->info = msgHandlerPtr->info;
        perDriverHandler->require_cache_serialization_types = msgHandlerPtr->require_cache_serialization_types;
        perDriverHandler->callback_registration_id = msgHandlerPtr->callback_registration_id;
        auto callbackState =
            std::make_shared<MessageCallbackState>(msgHandlerPtr->callback, msgHandlerPtr->callback_registration_id);
        callbackStates.emplace_back(callbackState);
        perDriverHandler->callback = [callbackState](MessageFrame& message, std::function<void()>&& release,
                                                     const internal::CallbackInvocationEnvelopeV1* envelope) {
            MW_ASSERT(callbackState->CallbackRegistrationId() != 0, "Callback registration id is not bound.");
            callbackState->Invoke(message, std::move(release), envelope);
        };

        MW_TRACE("Subscribe type '{}' for topic '{}' to driver '{}'.", msgType, topicName, itr->Name());
        if (itr->OnMessage(*perDriverHandler)) {
            if (!canonicalHandler) {
                canonicalHandler = std::move(perDriverHandler);
            } else {
                owned_legacy_message_handler_pool_.emplace_back(std::move(perDriverHandler));
            }
        } else {
            callbackState->Disable();
            owned_legacy_message_handler_pool_.emplace_back(std::move(perDriverHandler));
        }
    }
    if (!canonicalHandler) {
        return false;
    }

    if (!transport_catalog_ptr_->OnMessage(std::move(canonicalHandler))) {
        for (auto& callbackState : callbackStates) {
            callbackState->Disable();
        }
        owned_legacy_message_handler_pool_.emplace_back(std::move(canonicalHandler));
        return false;
    }
    return true;
}

bool TransportDriverDispatcher::RegisterSendType(SendTypeWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Publish type can only be registered when state is 'Init'.");
        return false;
    }

    auto sendTypeWrapperPtr = std::make_unique<SendTypeWrapper>(std::move(wrapper));

    std::string_view topicName = sendTypeWrapperPtr->info.topic_name;

    // initialize publish sequence for this topic (only in Init state)
    auto seqEmplace = pub_topic_seq_map_.try_emplace(std::string(topicName), 0);
    std::atomic<uint64_t>* seqCounterPtr = &seqEmplace.first->second;

    // create filter
    auto filterNameVec = GetFilterRules(topicName, publish_filters_rules_);
    publish_filter_bus_ptr_->CreateFilterCollectorIfNotExist(topicName, filterNameVec);
    const auto* filterCollectorPtr = &publish_filter_bus_ptr_->GetFilterCollector(topicName);

    // resolve drivers (Phase 7 §7.2 C2: same as the access overload).
    auto driverItr = pub_topics_driver_index_map_.find(topicName);
    if (driverItr == pub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, pub_topics_drivers_rules_);
        auto emplaceRet = pub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    // populate cached pointers before catalog takes ownership
    sendTypeWrapperPtr->cached_drivers = driverItr->second;
#ifdef IBMW_ENABLE_COMM_TRACE
    sendTypeWrapperPtr->cached_send_overlays = ResolveCommTraceSendOverlays(driverItr->second);
    if (!ValidateExactPublishOverlay(driverItr->second, sendTypeWrapperPtr->cached_send_overlays)) {
        MW_ERROR(
            "Exact communication tracing requires one publish driver with a valid "
            "CommTraceSendOverlayV1 for topic '{}'; selected_driver_count={}, valid_overlay_count={}.",
            topicName, driverItr->second.size(),
            std::count_if(sendTypeWrapperPtr->cached_send_overlays.begin(),
                          sendTypeWrapperPtr->cached_send_overlays.end(),
                          [](const auto* overlay) { return overlay != nullptr; }));
        return false;
    }
#endif
    sendTypeWrapperPtr->cached_seq_counter = seqCounterPtr;
    sendTypeWrapperPtr->cached_filter_collector = filterCollectorPtr;

    return CommitSendType(std::move(sendTypeWrapperPtr), driverItr->second);
}

bool TransportDriverDispatcher::RegisterSendType(SendTypeWrapper&& wrapper,
                                                 const std::vector<TransportDriver*>& drivers)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Publish type can only be registered when state is 'Init'.");
        return false;
    }
    if (drivers.empty() || std::any_of(drivers.begin(), drivers.end(), [this](const auto* driver) {
            return driver == nullptr ||
                   std::find(transport_driver_index_vec_.begin(), transport_driver_index_vec_.end(), driver) ==
                       transport_driver_index_vec_.end();
        })) {
        MW_ERROR("Explicit publisher registration requires registered drivers.");
        return false;
    }

    auto sendTypeWrapperPtr = std::make_unique<SendTypeWrapper>(std::move(wrapper));
    const std::string_view topicName = sendTypeWrapperPtr->info.topic_name;
    auto seqEmplace = pub_topic_seq_map_.try_emplace(std::string(topicName), 0);
    auto filterNames = GetFilterRules(topicName, publish_filters_rules_);
    publish_filter_bus_ptr_->CreateFilterCollectorIfNotExist(topicName, filterNames);
    sendTypeWrapperPtr->cached_drivers = drivers;
#ifdef IBMW_ENABLE_COMM_TRACE
    sendTypeWrapperPtr->cached_send_overlays = ResolveCommTraceSendOverlays(drivers);
#endif
    sendTypeWrapperPtr->cached_seq_counter = &seqEmplace.first->second;
    sendTypeWrapperPtr->cached_filter_collector = &publish_filter_bus_ptr_->GetFilterCollector(topicName);
    pub_topics_driver_index_map_.try_emplace(std::string(topicName), drivers);
    return CommitSendType(std::move(sendTypeWrapperPtr), drivers);
}

// Every driver must accept the publisher. If one refuses, the publisher is
// retired from the catalog, so Send() finds nothing for it on any driver; the
// wrapper itself stays alive because drivers that accepted it keep references.
// Metrics are registered only for publishers that every driver accepted.
bool TransportDriverDispatcher::CommitSendType(std::unique_ptr<SendTypeWrapper>&& sendTypeWrapperPtr,
                                               const std::vector<TransportDriver*>& drivers)
{
    SendTypeWrapper& sendTypeWrapper = *sendTypeWrapperPtr;
    if (!transport_catalog_ptr_->RegisterSendType(std::move(sendTypeWrapperPtr))) {
        return false;
    }

    const auto& info = sendTypeWrapper.info;
    bool ret = true;
    for (auto* driver : drivers) {
        MW_TRACE("Register publish type '{}' for topic '{}' to driver '{}'.", info.msg_type, info.topic_name,
                 driver->Name());
        ret &= driver->RegisterSendType(sendTypeWrapper);
    }
    if (!ret) [[unlikely]] {
        MW_ERROR(
            "A driver refused publish type '{}' for topic '{}', module '{}', pkg path '{}'; "
            "the publisher is disabled on all drivers.",
            info.msg_type, info.topic_name, info.module_name, info.pkg_path);
        transport_catalog_ptr_->RetireSendType(sendTypeWrapper);
        return false;
    }

#ifdef IBMW_ENABLE_CORE_METRICS
    observability::MetricsEntry* cachedMetricSlots = nullptr;
    try {
        (void)observability::CoreMetricsController().Register(this, &sendTypeWrapper, info.pkg_path, info.module_name,
                                                              info.topic_name, info.msg_type, drivers,
                                                              &cachedMetricSlots);
    } catch (...) {
        // Observability is fail-open and cannot alter publisher registration.
    }
    sendTypeWrapper.cached_metrics = cachedMetricSlots;
    sendTypeWrapper.cached_metrics_gate = cached_metrics_gate_;
#endif
    return true;
}

void TransportDriverDispatcher::Send(MessageFrame&& wrapper)
{
    // This framework overload remains stage-only. P0a exact publish entry is the
    // access Send overload, avoiding another per-send registration lookup here.
    IBMW_COMM_TRACE_SCOPE(publish_enter, publish_return);
    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("Method can only be called when state is 'Start'.");
        return;
    }

    auto publishMsgWrapperPtr = std::make_shared<MessageFrame>(std::move(wrapper));

    auto ctxRef = publishMsgWrapperPtr->ctx_ref;

    // Check ctx; claimed atomically so concurrent sends cannot both pass.
    const bool invalidContext =
        ctxRef.GetType() != ibmw_transport_context_type_t::IBMW_TRANSPORT_PUBLISHER_CONTEXT || !ctxRef.TrySetUsed();
#ifdef IBMW_ENABLE_CORE_METRICS
    {
        std::optional<observability::CachedMetricsReadGuard> metricsGuard;
        if (cached_metrics_gate_) {
            metricsGuard.emplace(cached_metrics_gate_);
        }
        observability::MetricsEntry* metricSlots = nullptr;
        if (metricsGuard && *metricsGuard) {
            const auto* sendType = transport_catalog_ptr_->GetSendTypeWrapperPtr(
                publishMsgWrapperPtr->info.msg_type, publishMsgWrapperPtr->info.topic_name,
                publishMsgWrapperPtr->info.pkg_path, publishMsgWrapperPtr->info.module_name);
            if (sendType) {
                metricSlots = sendType->cached_metrics;
            }
        }
        if (metricSlots) {
            metricSlots->logical->attempted.fetch_add(1, std::memory_order_relaxed);
            if (invalidContext) {
                metricSlots->logical->rejected.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
#endif
    if (invalidContext) {
        MW_WARN("Publish context has been used!");
        return;
    }

    // set publish sequence into context if available
    auto it = pub_topic_seq_map_.find(publishMsgWrapperPtr->info.topic_name);
    if (it != pub_topic_seq_map_.end()) {
        uint64_t seq = ++(it->second);
        SetMetaUint64(ctxRef, IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ, seq);
    }

    SetMetaUint64(ctxRef, IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP, ibmw::common::util::GetCurTimestampNs());

    // Find filter
    const auto& filterCollector = publish_filter_bus_ptr_->GetFilterCollector(publishMsgWrapperPtr->info.topic_name);

    // Start publish
    filterCollector.InvokeTransport(
        [this](MessageFrame& msgWrapper) {
            InvokePublishTaps(msgWrapper);
            if (state_.load() != State::kStart) {
                return;
            }
            std::string_view topicName = msgWrapper.info.topic_name;

            auto findItr = pub_topics_driver_index_map_.find(topicName);

            if (findItr == pub_topics_driver_index_map_.end()) [[unlikely]] {
                MW_WARN("Transport msg has no driver, topic: '{}'.", topicName);
                return;
            }

#ifdef IBMW_ENABLE_CORE_METRICS
            std::optional<observability::CachedMetricsReadGuard> metricsGuard;
            if (cached_metrics_gate_) {
                metricsGuard.emplace(cached_metrics_gate_);
            }
            observability::MetricsEntry* metricSlots = nullptr;
            if (metricsGuard && *metricsGuard) {
                const auto* sendType = transport_catalog_ptr_->GetSendTypeWrapperPtr(
                    msgWrapper.info.msg_type, msgWrapper.info.topic_name, msgWrapper.info.pkg_path,
                    msgWrapper.info.module_name);
                if (sendType) {
                    metricSlots = sendType->cached_metrics;
                }
            }
            if (metricSlots == nullptr) {
                for (auto* itr : findItr->second) {
                    MW_TRACE("Publish msg '{}' for topic '{}' to transport driver '{}'", msgWrapper.info.msg_type,
                             topicName, itr->Name());
                    itr->Send(msgWrapper);
                }
                return;
            }
#endif
            for (size_t driverIndex = 0; driverIndex < findItr->second.size(); ++driverIndex) {
                auto* itr = findItr->second[driverIndex];
                MW_TRACE("Publish msg '{}' for topic '{}' to transport driver '{}'", msgWrapper.info.msg_type,
                         topicName, itr->Name());
#ifdef IBMW_ENABLE_CORE_METRICS
                auto* metricSlot =
                    driverIndex < metricSlots->drivers.size() ? metricSlots->drivers[driverIndex] : nullptr;
                if (metricSlot) {
                    metricSlot->attempted.fetch_add(1, std::memory_order_relaxed);
                }
#endif
                itr->Send(msgWrapper);
#ifdef IBMW_ENABLE_CORE_METRICS
                if (metricSlot) {
                    metricSlot->returned.fetch_add(1, std::memory_order_relaxed);
                }
#endif
            }
        },
        *publishMsgWrapperPtr);
}

// Phase 7 §7.3 §K-3.3: dispatcher-level user Loan/PublishLoaned/ReleaseLoaned.
// Design notes
// ------------
// * Loan() reuses the SendTypeWrapper looked up by the same key that
//   Send() uses, so an application that has called RegisterSendType()
//   for a topic can immediately Loan() against it. The hot path skips
//   ctx-meta updates (pub_seq / pub_ts) and the publish filter chain
//   intentionally — this is the explicit zero-copy fast lane (§7.3 §F).
// * The first driver in cached_drivers whose LoanSample() returns true
//   wins. Multi-driver fan-out for loaned samples is not meaningful
//   (each driver would need its own loan), so a single source_driver is
//   recorded on the handle and PublishLoaned/ReleaseLoaned route back
//   to it via that field.
// * On any failure we return an empty handle (user_payload_ptr ==
//   nullptr, source_driver == nullptr) — callers must check.
LoanedSampleHandle TransportDriverDispatcher::Loan(LoanAccessInfoWrapper&& wrapper)
{
    LoanedSampleHandle handle{};

    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("Loan can only be called when state is 'Start'.");
        return handle;
    }

    auto msgType = util::ToStdStringView(wrapper.msg_type);
#ifdef IBMW_ENABLE_CORE_METRICS
    std::optional<observability::CachedMetricsReadGuard> metricsGuard;
    if (cached_metrics_gate_) {
        metricsGuard.emplace(cached_metrics_gate_);
    }
#endif

    if (wrapper.mode == LoanMode::kPodOnly) {
        try {
            const auto key = MakePodRegistrationKey(msgType, wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);
            const auto pod = pod_registration_map_.find(key);
            if (pod != pod_registration_map_.end()) {
                const auto& registration = *pod->second;
                LoanedSampleHandle candidate{};
#ifdef IBMW_ENABLE_CORE_METRICS
                auto* podMetrics = metricsGuard && *metricsGuard && observability::CoreMetricsController().Enabled()
                                       ? registration.cached_metrics
                                       : nullptr;
                if (podMetrics) {
                    observability::CoreMetricsController().registry().AddPodLoanAttempt(podMetrics->logical);
                }
#endif
                const bool loaned = registration.driver->LoanSample(registration.info, wrapper.requested_size,
                                                                    wrapper.mode, nullptr, candidate); // ctx = nullptr
                // LoanSample's established contract is its boolean result. Metrics may
                // observe malformed/incomplete side data, but must not turn a true
                // driver result into a transport failure.
                if (loaned) {
                    handle = candidate;
#ifdef IBMW_ENABLE_CORE_METRICS
                    if (podMetrics) {
                        observability::CoreMetricsController().registry().AddPodLoanSucceeded(podMetrics->logical);
                    }
#endif
                    return handle;
                }
#ifdef IBMW_ENABLE_CORE_METRICS
                if (podMetrics) {
                    observability::CoreMetricsController().registry().AddPodLoanFailed(podMetrics->logical);
                }
#endif
                return handle;
            }
        } catch (const std::exception& e) {
            MW_ERROR("Loan POD lookup failed: {}", e.what());
            return handle;
        }
    }

    const auto* sendTypeWrapperPtr = transport_catalog_ptr_->GetSendTypeWrapperPtr(
        msgType, wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);

    if (sendTypeWrapperPtr == nullptr) [[unlikely]] {
        if (wrapper.mode != LoanMode::kPodOnly) {
            MW_WARN("Loan publish type unregistered, msg_type: {}, topic_name: {}, pkg_path: {}, module_name: {}.",
                    msgType, wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);
            return handle;
        }
        MW_WARN("Loan POD type unregistered, msg_type: {}, topic_name: {}, pkg_path: {}, module_name: {}.", msgType,
                wrapper.topic_name, wrapper.pkg_path, wrapper.module_name);
        return handle;
    }

#ifdef IBMW_ENABLE_CORE_METRICS
    auto* metricSlots = metricsGuard && *metricsGuard ? sendTypeWrapperPtr->cached_metrics : nullptr;
    if (metricSlots) {
        metricSlots->logical->loan_attempted.fetch_add(1, std::memory_order_relaxed);
    }
#endif

    // Try drivers in registration order. Each attempt gets a fresh handle so a
    // failed driver cannot contaminate the next attempt.
    for (auto* driver : sendTypeWrapperPtr->cached_drivers) {
        LoanedSampleHandle candidate{};
        const bool loaned = driver->LoanSample(sendTypeWrapperPtr->info, wrapper.requested_size, wrapper.mode, nullptr,
                                               candidate); // ctx = nullptr
        if (loaned) {
            handle = candidate;
#ifdef IBMW_ENABLE_CORE_METRICS
            if (metricSlots) {
                metricSlots->logical->loan_succeeded.fetch_add(1, std::memory_order_relaxed);
            }
#endif
            return handle;
        }
    }

    // No driver returned a valid handle; failed/malformed candidates never
    // escape this iteration or contaminate a later driver's attempt.
#ifdef IBMW_ENABLE_CORE_METRICS
    if (metricSlots) {
        metricSlots->logical->loan_failed.fetch_add(1, std::memory_order_relaxed);
    }
#endif
    return handle;
}

void TransportDriverDispatcher::PublishLoaned(LoanedSampleHandle& handle)
{
    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("PublishLoaned can only be called when state is 'Start'.");
        return;
    }

    if (handle.source_driver == nullptr) [[unlikely]] {
        MW_WARN("PublishLoaned called on empty/already-consumed handle.");
        return;
    }

    auto* sourceDriver = handle.source_driver;
    if (!IsRegisteredDriver(sourceDriver)) [[unlikely]] {
        MW_ERROR("PublishLoaned called with a handle from an unknown driver; the handle is dropped.");
        handle = {};
        return;
    }
#ifdef IBMW_ENABLE_CORE_METRICS
    std::optional<observability::CachedMetricsReadGuard> metricsGuard;
    if (cached_metrics_gate_) {
        metricsGuard.emplace(cached_metrics_gate_);
    }
    // kPodOnly can also be issued through the ordinary catalog path. Without
    // changing the public handle ABI there is no stateless way to distinguish
    // those handles here, so publish metrics are deliberately deferred rather
    // than attributed to the wrong POD/ordinary series.
    auto* metricSlot = metricsGuard && *metricsGuard && handle.mode != LoanMode::kPodOnly &&
                               observability::CoreMetricsController().Enabled()
                           ? observability::CoreMetricsController().FindLoanDriver(*cached_metrics_gate_, sourceDriver)
                           : nullptr;
#endif
    sourceDriver->PublishLoaned(handle);
    handle = {};
#ifdef IBMW_ENABLE_CORE_METRICS
    // This records dispatcher invocation, not transport success: the driver API is void.
    if (metricSlot) {
        observability::CoreMetricsController().registry().AddLoanPublishCalled(metricSlot);
    }
#endif
}

void TransportDriverDispatcher::ReleaseLoaned(LoanedSampleHandle& handle)
{
    // Release tolerates Shutdown so RAII wrappers finishing teardown
    // don't spam warnings; only PreInit/Init are clearly wrong. After
    // Shutdown the source driver may already be destroyed, so the handle
    // is dropped without calling into it.
    auto st = state_.load();
    if (st != State::kStart) [[unlikely]] {
        if (st == State::kShutdown) {
            handle = {};
        } else {
            MW_WARN("ReleaseLoaned called before Start.");
        }
        return;
    }

    if (handle.source_driver == nullptr) {
        return; // already published or never loaned; silently no-op.
    }

    auto* sourceDriver = handle.source_driver;
    if (!IsRegisteredDriver(sourceDriver)) [[unlikely]] {
        MW_ERROR("ReleaseLoaned called with a handle from an unknown driver; the handle is dropped.");
        handle = {};
        return;
    }
#ifdef IBMW_ENABLE_CORE_METRICS
    std::optional<observability::CachedMetricsReadGuard> metricsGuard;
    if (cached_metrics_gate_) {
        metricsGuard.emplace(cached_metrics_gate_);
    }
    auto* metricSlot = metricsGuard && *metricsGuard && handle.mode != LoanMode::kPodOnly &&
                               observability::CoreMetricsController().Enabled()
                           ? observability::CoreMetricsController().FindLoanDriver(*cached_metrics_gate_, sourceDriver)
                           : nullptr;
#endif
    sourceDriver->ReleaseLoaned(handle);
    handle = {};
#ifdef IBMW_ENABLE_CORE_METRICS
    // This records dispatcher invocation, not transport success: the driver API is void.
    if (metricSlot) {
        observability::CoreMetricsController().registry().AddLoanReleaseCalled(metricSlot);
    }
#endif
}

// Phase 7 §7.3 §U: receiver-side zero-copy fast lane.
// Mirrors Loan() above: deliberately bypasses the catalog, the
// subscribe filter chain and the MessageFrame deserialization path so
// the user callback receives the driver's borrowed payload pointer
// directly (typically a SHM chunk payload). Drivers are tried in
// registration order via sub_topics_driver_index_map_; first one that
// returns true wins. Returns false if no driver supports zero-copy receive for
// this topic+type; it does not silently install an OnMessage subscription.
bool TransportDriverDispatcher::AttachLoaned(MessageHandlerAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Loaned msg can only be subscribed when state is 'Init'.");
        return false;
    }

    if (wrapper.msg_type_support == nullptr) [[unlikely]] {
        MW_ERROR("Msg type support is null.");
        return false;
    }

    if (wrapper.callback == nullptr) [[unlikely]] {
        MW_ERROR("Callback is null.");
        return false;
    }

    auto topicName = wrapper.topic_name;
    auto msgTypeSupportRef = ibmw::util::TypeSupportRef(wrapper.msg_type_support);
    auto msgType = msgTypeSupportRef.TypeName();

    // Type support follows the framework's static registration lifetime
    // contract; each per-driver handler copies this non-owning reference.
    const TransportInfo handlerInfo{.msg_type = std::string(msgType),
                                    .topic_name = std::string(topicName),
                                    .pkg_path = std::string(wrapper.pkg_path),
                                    .module_name = std::string(wrapper.module_name),
                                    .index = ++sub_topic_index_,
                                    .msg_type_support_ref = msgTypeSupportRef};

    auto subFuncSharedPtr = std::make_shared<ibmw::transport::LoanedMessageCallback>(wrapper.callback);

    // Resolve sub-topic driver list (lazy populate, same pattern as
    // OnMessage above).
    auto driverItr = sub_topics_driver_index_map_.find(topicName);
    if (driverItr == sub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, sub_topics_drivers_rules_);
        auto emplaceRet = sub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    // First-success-wins: ask each driver in registration order.
    for (auto* driver : driverItr->second) {
        auto callbackState = std::make_shared<LoanedCallbackState>(LoanedMessageHandlerCallback{});
#ifdef IBMW_ENABLE_CORE_METRICS
        std::shared_ptr<observability::Registry::LoanedReceiveSlot> metricSlot;
        auto& metrics = observability::CoreMetricsController();
        if (metrics.Enabled()) {
            try {
                metricSlot = metrics.RegisterLoanedReceive(this, callbackState.get(), topicName, msgType,
                                                           driver->Name(), callbackState);
            } catch (...) {
                metricSlot.reset();
            }
            if (metricSlot) {
                callbackState->SetMetricSlot(metricSlot);
            }
        }
#endif
        LoanedMessageHandlerCallback callback;
        LoanedMessageHandlerCallback outerCallback;
#ifdef IBMW_ENABLE_CORE_METRICS
        if (metricSlot) {
            callback = [this, subFuncSharedPtr, metricSlot](const ibmw_transport_context_base_t* ctxPtr,
                                                            const void* payloadPtr, size_t payloadSize,
                                                            std::function<void()>&& inputReleaseCallback) {
                ibmw::transport::SubscriberReleaseCallback releaseCallback(std::move(inputReleaseCallback));
                try {
                    {
                        IBMW_COMM_TRACE_CALLBACK_SCOPE();
                        (*subFuncSharedPtr)(ctxPtr, payloadPtr, payloadSize, releaseCallback.NativeHandle());
                    }
                    metricSlot->callback_completed.fetch_add(1, std::memory_order_relaxed);
                } catch (const std::exception& e) {
                    metricSlot->callback_threw_std.fetch_add(1, std::memory_order_relaxed);
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    metricSlot->callback_threw_nonstd.fetch_add(1, std::memory_order_relaxed);
                    MW_ERROR("Loaned subscriber callback threw an unknown exception.");
                }
                if (releaseCallback) {
                    releaseCallback();
                }
            };
            outerCallback = [callbackState, metricSlot](const ibmw_transport_context_base_t* ctxPtr,
                                                        const void* payloadPtr, size_t payloadSize,
                                                        std::function<void()>&& release) {
                // Wrap outside the registration gate: a failed-driver or lifecycle
                // residual is not entered, but an actual release is still auditable.
                InvokeWithReleaseMetrics(callbackState, metricSlot, ctxPtr, payloadPtr, payloadSize,
                                         std::move(release));
            };
        } else
#endif
        {
            callback = [this, subFuncSharedPtr](const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr,
                                                size_t payloadSize, std::function<void()>&& inputReleaseCallback) {
                ibmw::transport::SubscriberReleaseCallback releaseCallback(std::move(inputReleaseCallback));
                try {
                    IBMW_COMM_TRACE_CALLBACK_SCOPE();
                    (*subFuncSharedPtr)(ctxPtr, payloadPtr, payloadSize, releaseCallback.NativeHandle());
                } catch (const std::exception& e) {
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    MW_ERROR("Loaned subscriber callback threw an unknown exception.");
                }
                if (releaseCallback) {
                    releaseCallback();
                }
            };
            outerCallback = [callbackState](const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr,
                                            size_t payloadSize, std::function<void()>&& release) {
                callbackState->Invoke(ctxPtr, payloadPtr, payloadSize, std::move(release));
            };
        }
        callbackState->SetCallback(std::move(callback));
        LoanedMessageHandlerWrapper loanedHandler{.info = handlerInfo, .callback = std::move(outerCallback)};
        MW_TRACE("AttachLoaned type '{}' for topic '{}' to driver '{}'.", msgType, topicName, driver->Name());
        if (driver->AttachLoaned(loanedHandler)) {
            return true;
        }
        callbackState->Disable();
#ifdef IBMW_ENABLE_CORE_METRICS
        observability::CoreMetricsController().UnregisterLoanedReceive(this, callbackState.get());
#endif
    }

    MW_WARN(
        "No driver supports zero-copy receive for topic '{}' (msg_type '{}'). "
        "zero-copy receive is unavailable.",
        topicName, msgType);
    return false;
}

std::unique_ptr<LoanedSubscriptionHandle> TransportDriverDispatcher::AttachLoanedRetained(
    MessageHandlerAccessInfoWrapper&& wrapper, RetainedLoanOptions options)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Retained loaned msg can only be subscribed when state is 'Init'.");
        return nullptr;
    }
    if (wrapper.msg_type_support == nullptr || wrapper.callback == nullptr || options.max_outstanding == 0)
        [[unlikely]] {
        MW_ERROR("Invalid retained loan subscription arguments.");
        return nullptr;
    }

    auto topicName = wrapper.topic_name;
    auto msgTypeSupportRef = ibmw::util::TypeSupportRef(wrapper.msg_type_support);
    auto msgType = msgTypeSupportRef.TypeName();

    // Type support follows the framework's static registration lifetime
    // contract; each per-driver handler copies this non-owning reference.
    const TransportInfo handlerInfo{.msg_type = std::string(msgType),
                                    .topic_name = std::string(topicName),
                                    .pkg_path = std::string(wrapper.pkg_path),
                                    .module_name = std::string(wrapper.module_name),
                                    .index = ++sub_topic_index_,
                                    .msg_type_support_ref = msgTypeSupportRef};

    auto subFuncSharedPtr = std::make_shared<ibmw::transport::LoanedMessageCallback>(wrapper.callback);
    auto driverItr = sub_topics_driver_index_map_.find(topicName);
    if (driverItr == sub_topics_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(topicName, sub_topics_drivers_rules_);
        auto emplaceRet = sub_topics_driver_index_map_.emplace(topicName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    for (auto* driver : driverItr->second) {
        const auto capabilities = transport_driver_capabilities_map_.find(driver);
        if (capabilities == transport_driver_capabilities_map_.end() ||
            capabilities->second.retained_loan_v1 == nullptr) {
            continue;
        }
        auto callbackState = std::make_shared<LoanedCallbackState>(LoanedMessageHandlerCallback{});
#ifdef IBMW_ENABLE_CORE_METRICS
        std::shared_ptr<observability::Registry::LoanedReceiveSlot> metricSlot;
        auto& metrics = observability::CoreMetricsController();
        if (metrics.Enabled()) {
            try {
                metricSlot = metrics.RegisterLoanedReceive(this, callbackState.get(), topicName, msgType,
                                                           driver->Name(), callbackState);
            } catch (...) {
                metricSlot.reset();
            }
            if (metricSlot) {
                callbackState->SetMetricSlot(metricSlot);
            }
        }
#endif
        LoanedMessageHandlerCallback callback;
        LoanedMessageHandlerCallback outerCallback;
#ifdef IBMW_ENABLE_CORE_METRICS
        if (metricSlot) {
            callback = [this, subFuncSharedPtr, metricSlot](const ibmw_transport_context_base_t* ctxPtr,
                                                            const void* payloadPtr, size_t payloadSize,
                                                            std::function<void()>&& inputReleaseCallback) {
                ibmw::transport::SubscriberReleaseCallback releaseCallback(std::move(inputReleaseCallback));
                try {
                    {
                        IBMW_COMM_TRACE_CALLBACK_SCOPE();
                        (*subFuncSharedPtr)(ctxPtr, payloadPtr, payloadSize, releaseCallback.NativeHandle());
                    }
                    metricSlot->callback_completed.fetch_add(1, std::memory_order_relaxed);
                } catch (const std::exception& e) {
                    metricSlot->callback_threw_std.fetch_add(1, std::memory_order_relaxed);
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    metricSlot->callback_threw_nonstd.fetch_add(1, std::memory_order_relaxed);
                    MW_ERROR("Retained loan subscriber callback threw an unknown exception.");
                }
                if (releaseCallback) {
                    releaseCallback();
                }
            };
            outerCallback = [callbackState, metricSlot](const ibmw_transport_context_base_t* ctxPtr,
                                                        const void* payloadPtr, size_t payloadSize,
                                                        std::function<void()>&& release) {
                InvokeWithReleaseMetrics(callbackState, metricSlot, ctxPtr, payloadPtr, payloadSize,
                                         std::move(release));
            };
        } else
#endif
        {
            callback = [this, subFuncSharedPtr](const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr,
                                                size_t payloadSize, std::function<void()>&& inputReleaseCallback) {
                ibmw::transport::SubscriberReleaseCallback releaseCallback(std::move(inputReleaseCallback));
                try {
                    IBMW_COMM_TRACE_CALLBACK_SCOPE();
                    (*subFuncSharedPtr)(ctxPtr, payloadPtr, payloadSize, releaseCallback.NativeHandle());
                } catch (const std::exception& e) {
                    MW_ERROR("{}", e.what());
                } catch (...) {
                    MW_ERROR("Retained loan subscriber callback threw an unknown exception.");
                }
                if (releaseCallback) {
                    releaseCallback();
                }
            };
            outerCallback = [callbackState](const ibmw_transport_context_base_t* ctxPtr, const void* payloadPtr,
                                            size_t payloadSize, std::function<void()>&& release) {
                callbackState->Invoke(ctxPtr, payloadPtr, payloadSize, std::move(release));
            };
        }
        callbackState->SetCallback(std::move(callback));
        LoanedMessageHandlerWrapper loanedHandler{.info = handlerInfo, .callback = std::move(outerCallback)};
        MW_TRACE("AttachLoanedRetained type '{}' for topic '{}' to driver '{}'.", msgType, topicName, driver->Name());
        auto subscription = capabilities->second.retained_loan_v1->AttachLoanedRetained(loanedHandler, options);
        if (!subscription) {
            callbackState->Disable();
#ifdef IBMW_ENABLE_CORE_METRICS
            observability::CoreMetricsController().UnregisterLoanedReceive(this, callbackState.get());
#endif
            MW_WARN("Driver '{}' rejected retained zero-copy receive for topic '{}' (msg_type '{}').", driver->Name(),
                    topicName, msgType);
            continue;
        }
        return std::make_unique<GatedLoanedSubscriptionHandle>(std::move(subscription), callbackState);
    }

    MW_WARN(
        "No driver has retained zero-copy receive capability for topic '{}' "
        "(msg_type '{}').",
        topicName, msgType);
    return nullptr;
}

} // namespace ibmw::runtime::core::transport
