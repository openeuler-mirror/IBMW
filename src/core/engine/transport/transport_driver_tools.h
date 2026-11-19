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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

#include "engine/transport/transport_catalog.h"
#include "observability/comm_trace.h"

namespace ibmw::runtime::core::transport {

class MessageHandlerTool {
public:
    MessageHandlerTool() = default;
    ~MessageHandlerTool() = default;

    MessageHandlerTool(const MessageHandlerTool&) = delete;
    MessageHandlerTool& operator=(const MessageHandlerTool&) = delete;

    void AddMessageHandlerWrapper(const runtime::core::transport::MessageHandlerWrapper* msgHandlerPtr)
    {
        require_cache_serialization_types_.insert(msgHandlerPtr->require_cache_serialization_types.begin(),
                                                  msgHandlerPtr->require_cache_serialization_types.end());
        msg_handler_vec_.emplace_back(msgHandlerPtr);
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                           const runtime::core::transport::MessageHandlerWrapper& msgMsgHandler,
                           const std::shared_ptr<void>& msgPtr) const
    {
        DoMessageCallbackWithInvoker(ctxPtr, msgMsgHandler, msgPtr,
                                     [](const runtime::core::transport::MessageHandlerWrapper& handler, auto&& invoke) {
                                         invoke(handler, nullptr);
                                     });
    }

    // Internal transport hook for authoritative delivery identity. The identity
    // stays out of MessageFrame and all public transport ABIs.
    template <typename CallbackInvoker>
    void DoMessageCallbackWithInvoker(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                                      const runtime::core::transport::MessageHandlerWrapper& msgMsgHandler,
                                      const std::shared_ptr<void>& msgPtr, CallbackInvoker&& callbackInvoker) const
    {
        MW_ASSERT(!msg_handler_vec_.empty() && &msgMsgHandler == msg_handler_vec_[0], "Unexpected errors.");

        runtime::core::transport::MessageFrame subMsgWrapper{
            .info = msgMsgHandler.info, .msg_ptr = msgPtr.get(), .ctx_ref = ctxPtr};

        subMsgWrapper.msg_cache_ptr = msgPtr;

        {
            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msgMsgHandler.callback_registration_id);
            callbackInvoker(
                msgMsgHandler,
                [&subMsgWrapper, &ctxPtr](const auto& handler, const internal::CallbackInvocationEnvelopeV1* envelope) {
                    handler.callback(subMsgWrapper, [ctxPtr]() {}, envelope);
                });
        }

        if (msg_handler_vec_.size() == 1) {
            return;
        }

        auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>();
        auto serializationType = msgMsgHandler.info.msg_type_support_ref.DefaultSerializationType();

        bool serializeRet = msgMsgHandler.info.msg_type_support_ref.Serialize(
            serializationType, msgPtr.get(), bufferArrayPtr->AllocatorNativeHandle(),
            bufferArrayPtr->BufferArrayNativeHandle());

        // The first handler already ran; a message that cannot be re-serialized
        // only skips the remaining local subscribers.
        if (!serializeRet) [[unlikely]] {
            serialize_failure_count_.fetch_add(1, std::memory_order_relaxed);
            MW_LOG_INTERVAL(5000, FailureLogger(), ibmw::common::util::kLogLevelWarn,
                            "Serialize failed, msg type: {}, topic: {}.", msgMsgHandler.info.msg_type,
                            msgMsgHandler.info.topic_name);
            return;
        }

        auto* ptr = bufferArrayPtr.get();
        auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
            new ibmw::util::BufferArrayView(*ptr),
            [bufferArrayPtr{std::move(bufferArrayPtr)}](const auto* ptr) { delete ptr; });

        for (size_t ii = 1; ii < msg_handler_vec_.size(); ++ii) {
            const auto* msgHandlerPtr = msg_handler_vec_[ii];
            runtime::core::transport::MessageFrame subMsgWrapper{
                .info = msgHandlerPtr->info, .msg_ptr = nullptr, .ctx_ref = ctxPtr};

            subMsgWrapper.serialization_cache.emplace(serializationType, bufferArrayViewPtr);

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msgHandlerPtr->callback_registration_id);
            callbackInvoker(
                *msgHandlerPtr,
                [&subMsgWrapper, &ctxPtr](const auto& handler, const internal::CallbackInvocationEnvelopeV1* envelope) {
                    handler.callback(subMsgWrapper, [ctxPtr]() {}, envelope);
                });
        }
    }

    size_t MessageHandlerCount() const noexcept { return msg_handler_vec_.size(); }

    uint64_t SerializeFailureCount() const noexcept { return serialize_failure_count_.load(std::memory_order_relaxed); }

    uint64_t DeserializeFailureCount() const noexcept
    {
        return deserialize_failure_count_.load(std::memory_order_relaxed);
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                           const std::string& serializationType,
                           const ibmw::util::BufferArrayView& bufferArrayView) const
    {
        bool needCacheFlag =
            (require_cache_serialization_types_.find(serializationType) != require_cache_serialization_types_.end());

        if (!needCacheFlag) {
            DoMessageCallbackWithoutCache(ctxPtr, serializationType, bufferArrayView);
        } else {
            const auto* bufferArrayData = bufferArrayView.Data();
            const size_t bufferArrayLen = bufferArrayView.Size();
            size_t msgSize = bufferArrayView.BufferSize();

            std::unique_ptr<std::vector<uint8_t>> bufferPtr = std::make_unique<std::vector<uint8_t>>(msgSize);
            uint8_t* curPos = bufferPtr->data();
            for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
                std::copy_n(static_cast<const uint8_t*>(bufferArrayData[ii].data), bufferArrayData[ii].len, curPos);
                curPos += bufferArrayData[ii].len;
            }

            auto* ptr = bufferPtr.get();
            auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
                new ibmw::util::BufferArrayView(ptr->data(), ptr->size()),
                [bufferPtr{std::move(bufferPtr)}](const auto* ptr) { delete ptr; });

            DoMessageCallbackWithCache(ctxPtr, serializationType, bufferArrayViewPtr);
        }
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                           const std::string& serializationType, const void* data, size_t len) const
    {
        bool needCacheFlag =
            (require_cache_serialization_types_.find(serializationType) != require_cache_serialization_types_.end());

        if (!needCacheFlag) {
            ibmw::util::BufferArrayView bufferArrayView(data, len);
            DoMessageCallbackWithoutCache(ctxPtr, serializationType, bufferArrayView);
        } else {
            std::unique_ptr<std::vector<uint8_t>> bufferPtr = std::make_unique<std::vector<uint8_t>>(len);
            std::copy_n(static_cast<const uint8_t*>(data), len, bufferPtr->data());

            auto* ptr = bufferPtr.get();
            auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
                new ibmw::util::BufferArrayView(ptr->data(), ptr->size()),
                [bufferPtr{std::move(bufferPtr)}](const auto* ptr) { delete ptr; });

            DoMessageCallbackWithCache(ctxPtr, serializationType, bufferArrayViewPtr);
        }
    }

private:
    // The tool is shared by core and every driver and has no logger of its own;
    // it is only used on the failure paths.
    static const ibmw::common::util::LoggerWrapper& FailureLogger()
    {
        static const ibmw::common::util::LoggerWrapper kLogger;
        return kLogger;
    }

    void DoMessageCallbackWithoutCache(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                                       const std::string& serializationType,
                                       const ibmw::util::BufferArrayView& bufferArrayView) const
    {
        for (const auto* msgHandlerPtr : msg_handler_vec_) {
            auto subscribeTypeSupportRef = msgHandlerPtr->info.msg_type_support_ref;

            std::shared_ptr<void> msgPtr = subscribeTypeSupportRef.CreateSharedPtr();

            bool deserializeRet =
                subscribeTypeSupportRef.Deserialize(serializationType, *(bufferArrayView.NativeHandle()), msgPtr.get());

            // The payload comes from the peer: a malformed message is dropped for
            // this subscriber instead of throwing out of the transport thread.
            if (!deserializeRet) [[unlikely]] {
                deserialize_failure_count_.fetch_add(1, std::memory_order_relaxed);
                MW_LOG_INTERVAL(5000, FailureLogger(), ibmw::common::util::kLogLevelWarn,
                                "Msg deserialize failed, msg type: {}, topic: {}, serialization type: {}.",
                                msgHandlerPtr->info.msg_type, msgHandlerPtr->info.topic_name, serializationType);
                continue;
            }

            runtime::core::transport::MessageFrame subMsgWrapper{
                .info = msgHandlerPtr->info, .msg_ptr = msgPtr.get(), .ctx_ref = ctxPtr};

            subMsgWrapper.msg_cache_ptr = msgPtr;

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msgHandlerPtr->callback_registration_id);
            msgHandlerPtr->callback(subMsgWrapper, [ctxPtr]() {}, nullptr);
        }
    }

    void DoMessageCallbackWithCache(const std::shared_ptr<ibmw::transport::Context>& ctxPtr,
                                    const std::string& serializationType,
                                    const std::shared_ptr<ibmw::util::BufferArrayView>& bufferArrayViewPtr) const
    {
        for (const auto* msgHandlerPtr : msg_handler_vec_) {
            runtime::core::transport::MessageFrame subMsgWrapper{
                .info = msgHandlerPtr->info, .msg_ptr = nullptr, .ctx_ref = ctxPtr};

            subMsgWrapper.serialization_cache.emplace(serializationType, bufferArrayViewPtr);

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msgHandlerPtr->callback_registration_id);
            msgHandlerPtr->callback(subMsgWrapper, [ctxPtr]() {}, nullptr);
        }
    }

private:
    std::vector<const runtime::core::transport::MessageHandlerWrapper*> msg_handler_vec_;
    std::unordered_set<std::string> require_cache_serialization_types_;
    mutable std::atomic<uint64_t> serialize_failure_count_{0};
    mutable std::atomic<uint64_t> deserialize_failure_count_{0};
};

inline void CheckMsg(MessageFrame& msgWrapper)
{
    if (msgWrapper.msg_ptr != nullptr) {
        return;
    }

    const auto& serializationCache = msgWrapper.serialization_cache;
    const auto& info = msgWrapper.info;

    MW_ASSERT(!serializationCache.empty(), "Can not get msg, msg is null and serialization cache is empty.");

    if (serializationCache.size() == 1) {
        auto msgCachePtr = info.msg_type_support_ref.CreateSharedPtr();

        const auto& serializationType = serializationCache.begin()->first;
        auto bufferArrayViewPtr = serializationCache.begin()->second;

        bool deserializeRet = info.msg_type_support_ref.Deserialize(
            serializationType, *(bufferArrayViewPtr->NativeHandle()), msgCachePtr.get());

        MW_ASSERT(deserializeRet, "Can not get msg, msg is null and deserialize failed.");

        msgWrapper.msg_cache_ptr = std::move(msgCachePtr);
        msgWrapper.msg_ptr = msgWrapper.msg_cache_ptr.get();
        return;
    }

    auto serializationTypeSpan = info.msg_type_support_ref.SerializationTypesSupportedListSpan();

    for (auto item : serializationTypeSpan) {
        auto serializationType = ibmw::util::ToStdStringView(item);

        auto finditr = serializationCache.find(serializationType);
        if (finditr == serializationCache.end()) [[unlikely]] {
            continue;
        }

        auto msgCachePtr = info.msg_type_support_ref.CreateSharedPtr();

        auto bufferArrayViewPtr = finditr->second;

        bool deserializeRet = info.msg_type_support_ref.Deserialize(
            serializationType, *(bufferArrayViewPtr->NativeHandle()), msgCachePtr.get());

        MW_ASSERT(deserializeRet, "Can not get msg, msg is null and deserialize failed.");

        msgWrapper.msg_cache_ptr = std::move(msgCachePtr);
        msgWrapper.msg_ptr = msgWrapper.msg_cache_ptr.get();
        return;
    }

    throw ibmw::common::util::IbmwException("Can not get msg, msg is null and can not deserialize from cache.");
}

inline bool TryCheckMsg(MessageFrame& msgWrapper) noexcept
{
    try {
        CheckMsg(msgWrapper);
        return true;
    } catch (...) {
        return false;
    }
}

inline std::shared_ptr<ibmw::util::BufferArrayView> SerializeMsgWithCache(MessageFrame& msgWrapper,
                                                                          std::string_view serializationType)
{
    auto& serializationCache = msgWrapper.serialization_cache;
    const auto& info = msgWrapper.info;

    auto finditr = serializationCache.find(serializationType);
    if (finditr != serializationCache.end()) {
        return finditr->second;
    }

    CheckMsg(msgWrapper);

    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>();
    bool serializeRet = info.msg_type_support_ref.Serialize(serializationType, msgWrapper.msg_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());

    MW_ASSERT(serializeRet, "Serialize failed.");

    auto* ptr = bufferArrayPtr.get();
    auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
        new ibmw::util::BufferArrayView(*ptr),
        [bufferArrayPtr{std::move(bufferArrayPtr)}](const auto* ptr) { delete ptr; });

    serializationCache.emplace(serializationType, bufferArrayViewPtr);

    return bufferArrayViewPtr;
}

inline std::shared_ptr<ibmw::util::BufferArrayView> TrySerializeMsgWithCache(
    MessageFrame& msgWrapper, std::string_view serializationType) noexcept
{
    try {
        return SerializeMsgWithCache(msgWrapper, serializationType);
    } catch (...) {
        return {};
    }
}

} // namespace ibmw::runtime::core::transport
