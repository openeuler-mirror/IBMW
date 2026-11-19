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

    void AddMessageHandlerWrapper(const runtime::core::transport::MessageHandlerWrapper* msg_handler_ptr)
    {
        require_cache_serialization_types_.insert(msg_handler_ptr->require_cache_serialization_types.begin(),
                                                  msg_handler_ptr->require_cache_serialization_types.end());
        msg_handler_vec_.emplace_back(msg_handler_ptr);
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                           const runtime::core::transport::MessageHandlerWrapper& msg_msg_handler,
                           const std::shared_ptr<void>& msg_ptr) const
    {
        DoMessageCallbackWithInvoker(ctx_ptr, msg_msg_handler, msg_ptr,
                                     [](const runtime::core::transport::MessageHandlerWrapper& handler, auto&& invoke) {
                                         invoke(handler, nullptr);
                                     });
    }

    // Internal transport hook for authoritative delivery identity. The identity
    // stays out of MessageFrame and all public transport ABIs.
    template <typename CallbackInvoker>
    void DoMessageCallbackWithInvoker(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                                      const runtime::core::transport::MessageHandlerWrapper& msg_msg_handler,
                                      const std::shared_ptr<void>& msg_ptr, CallbackInvoker&& callback_invoker) const
    {
        MW_ASSERT(!msg_handler_vec_.empty() && &msg_msg_handler == msg_handler_vec_[0], "Unexpected errors.");

        runtime::core::transport::MessageFrame sub_msg_wrapper{
            .info = msg_msg_handler.info, .msg_ptr = msg_ptr.get(), .ctx_ref = ctx_ptr};

        sub_msg_wrapper.msg_cache_ptr = msg_ptr;

        {
            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msg_msg_handler.callback_registration_id);
            callback_invoker(msg_msg_handler,
                             [&](const auto& handler, const internal::CallbackInvocationEnvelopeV1* envelope) {
                                 handler.callback(sub_msg_wrapper, [ctx_ptr]() {}, envelope);
                             });
        }

        if (msg_handler_vec_.size() == 1) {
            return;
        }

        auto buffer_array_ptr = std::make_unique<ibmw::util::BufferArray>();
        auto serialization_type = msg_msg_handler.info.msg_type_support_ref.DefaultSerializationType();

        bool serialize_ret = msg_msg_handler.info.msg_type_support_ref.Serialize(
            serialization_type, msg_ptr.get(), buffer_array_ptr->AllocatorNativeHandle(),
            buffer_array_ptr->BufferArrayNativeHandle());

        // The first handler already ran; a message that cannot be re-serialized
        // only skips the remaining local subscribers.
        if (!serialize_ret) [[unlikely]] {
            serialize_failure_count_.fetch_add(1, std::memory_order_relaxed);
            MW_LOG_INTERVAL(5000, FailureLogger(), ibmw::common::util::kLogLevelWarn,
                            "Serialize failed, msg type: {}, topic: {}.", msg_msg_handler.info.msg_type,
                            msg_msg_handler.info.topic_name);
            return;
        }

        auto* ptr = buffer_array_ptr.get();
        auto buffer_array_view_ptr = std::shared_ptr<ibmw::util::BufferArrayView>(
            new ibmw::util::BufferArrayView(*ptr),
            [buffer_array_ptr{std::move(buffer_array_ptr)}](const auto* ptr) { delete ptr; });

        for (size_t ii = 1; ii < msg_handler_vec_.size(); ++ii) {
            const auto* msg_handler_ptr = msg_handler_vec_[ii];
            runtime::core::transport::MessageFrame sub_msg_wrapper{
                .info = msg_handler_ptr->info, .msg_ptr = nullptr, .ctx_ref = ctx_ptr};

            sub_msg_wrapper.serialization_cache.emplace(serialization_type, buffer_array_view_ptr);

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msg_handler_ptr->callback_registration_id);
            callback_invoker(*msg_handler_ptr,
                             [&](const auto& handler, const internal::CallbackInvocationEnvelopeV1* envelope) {
                                 handler.callback(sub_msg_wrapper, [ctx_ptr]() {}, envelope);
                             });
        }
    }

    size_t MessageHandlerCount() const noexcept { return msg_handler_vec_.size(); }

    uint64_t SerializeFailureCount() const noexcept { return serialize_failure_count_.load(std::memory_order_relaxed); }

    uint64_t DeserializeFailureCount() const noexcept
    {
        return deserialize_failure_count_.load(std::memory_order_relaxed);
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                           const std::string& serialization_type,
                           const ibmw::util::BufferArrayView& buffer_array_view) const
    {
        bool need_cache_flag =
            (require_cache_serialization_types_.find(serialization_type) != require_cache_serialization_types_.end());

        if (!need_cache_flag) {
            DoMessageCallbackWithoutCache(ctx_ptr, serialization_type, buffer_array_view);
        } else {
            const auto* buffer_array_data = buffer_array_view.Data();
            const size_t buffer_array_len = buffer_array_view.Size();
            size_t msg_size = buffer_array_view.BufferSize();

            std::unique_ptr<std::vector<uint8_t>> buffer_ptr = std::make_unique<std::vector<uint8_t>>(msg_size);
            uint8_t* cur_pos = buffer_ptr->data();
            for (size_t ii = 0; ii < buffer_array_len; ++ii) {
                memcpy(cur_pos, buffer_array_data[ii].data, buffer_array_data[ii].len);
                cur_pos += buffer_array_data[ii].len;
            }

            auto* ptr = buffer_ptr.get();
            auto buffer_array_view_ptr = std::shared_ptr<ibmw::util::BufferArrayView>(
                new ibmw::util::BufferArrayView(ptr->data(), ptr->size()),
                [buffer_ptr{std::move(buffer_ptr)}](const auto* ptr) { delete ptr; });

            DoMessageCallbackWithCache(ctx_ptr, serialization_type, buffer_array_view_ptr);
        }
    }

    void DoMessageCallback(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                           const std::string& serialization_type, const void* data, size_t len) const
    {
        bool need_cache_flag =
            (require_cache_serialization_types_.find(serialization_type) != require_cache_serialization_types_.end());

        if (!need_cache_flag) {
            ibmw::util::BufferArrayView buffer_array_view(data, len);
            DoMessageCallbackWithoutCache(ctx_ptr, serialization_type, buffer_array_view);
        } else {
            std::unique_ptr<std::vector<uint8_t>> buffer_ptr = std::make_unique<std::vector<uint8_t>>(len);
            memcpy(buffer_ptr->data(), data, len);

            auto* ptr = buffer_ptr.get();
            auto buffer_array_view_ptr = std::shared_ptr<ibmw::util::BufferArrayView>(
                new ibmw::util::BufferArrayView(ptr->data(), ptr->size()),
                [buffer_ptr{std::move(buffer_ptr)}](const auto* ptr) { delete ptr; });

            DoMessageCallbackWithCache(ctx_ptr, serialization_type, buffer_array_view_ptr);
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

    void DoMessageCallbackWithoutCache(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                                       const std::string& serialization_type,
                                       const ibmw::util::BufferArrayView& buffer_array_view) const
    {
        for (const auto* msg_handler_ptr : msg_handler_vec_) {
            auto subscribe_type_support_ref = msg_handler_ptr->info.msg_type_support_ref;

            std::shared_ptr<void> msg_ptr = subscribe_type_support_ref.CreateSharedPtr();

            bool deserialize_ret = subscribe_type_support_ref.Deserialize(
                serialization_type, *(buffer_array_view.NativeHandle()), msg_ptr.get());

            // The payload comes from the peer: a malformed message is dropped for
            // this subscriber instead of throwing out of the transport thread.
            if (!deserialize_ret) [[unlikely]] {
                deserialize_failure_count_.fetch_add(1, std::memory_order_relaxed);
                MW_LOG_INTERVAL(5000, FailureLogger(), ibmw::common::util::kLogLevelWarn,
                                "Msg deserialize failed, msg type: {}, topic: {}, serialization type: {}.",
                                msg_handler_ptr->info.msg_type, msg_handler_ptr->info.topic_name, serialization_type);
                continue;
            }

            runtime::core::transport::MessageFrame sub_msg_wrapper{
                .info = msg_handler_ptr->info, .msg_ptr = msg_ptr.get(), .ctx_ref = ctx_ptr};

            sub_msg_wrapper.msg_cache_ptr = msg_ptr;

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msg_handler_ptr->callback_registration_id);
            msg_handler_ptr->callback(sub_msg_wrapper, [ctx_ptr]() {}, nullptr);
        }
    }

    void DoMessageCallbackWithCache(const std::shared_ptr<ibmw::transport::Context>& ctx_ptr,
                                    const std::string& serialization_type,
                                    const std::shared_ptr<ibmw::util::BufferArrayView>& buffer_array_view_ptr) const
    {
        for (const auto* msg_handler_ptr : msg_handler_vec_) {
            runtime::core::transport::MessageFrame sub_msg_wrapper{
                .info = msg_handler_ptr->info, .msg_ptr = nullptr, .ctx_ref = ctx_ptr};

            sub_msg_wrapper.serialization_cache.emplace(serialization_type, buffer_array_view_ptr);

            IBMW_COMM_TRACE_CALLBACK_REGISTRATION_SCOPE(msg_handler_ptr->callback_registration_id);
            msg_handler_ptr->callback(sub_msg_wrapper, [ctx_ptr]() {}, nullptr);
        }
    }

private:
    std::vector<const runtime::core::transport::MessageHandlerWrapper*> msg_handler_vec_;
    std::unordered_set<std::string> require_cache_serialization_types_;
    mutable std::atomic<uint64_t> serialize_failure_count_{0};
    mutable std::atomic<uint64_t> deserialize_failure_count_{0};
};

inline void CheckMsg(MessageFrame& msg_wrapper)
{
    if (msg_wrapper.msg_ptr != nullptr) {
        return;
    }

    const auto& serialization_cache = msg_wrapper.serialization_cache;
    const auto& info = msg_wrapper.info;

    MW_ASSERT(!serialization_cache.empty(), "Can not get msg, msg is null and serialization cache is empty.");

    if (serialization_cache.size() == 1) {
        auto msg_cache_ptr = info.msg_type_support_ref.CreateSharedPtr();

        const auto& serialization_type = serialization_cache.begin()->first;
        auto buffer_array_view_ptr = serialization_cache.begin()->second;

        bool deserialize_ret = info.msg_type_support_ref.Deserialize(
            serialization_type, *(buffer_array_view_ptr->NativeHandle()), msg_cache_ptr.get());

        MW_ASSERT(deserialize_ret, "Can not get msg, msg is null and deserialize failed.");

        msg_wrapper.msg_cache_ptr = std::move(msg_cache_ptr);
        msg_wrapper.msg_ptr = msg_wrapper.msg_cache_ptr.get();
        return;
    }

    auto serialization_type_span = info.msg_type_support_ref.SerializationTypesSupportedListSpan();

    for (auto item : serialization_type_span) {
        auto serialization_type = ibmw::util::ToStdStringView(item);

        auto finditr = serialization_cache.find(serialization_type);
        if (finditr == serialization_cache.end()) [[unlikely]] {
            continue;
        }

        auto msg_cache_ptr = info.msg_type_support_ref.CreateSharedPtr();

        auto buffer_array_view_ptr = finditr->second;

        bool deserialize_ret = info.msg_type_support_ref.Deserialize(
            serialization_type, *(buffer_array_view_ptr->NativeHandle()), msg_cache_ptr.get());

        MW_ASSERT(deserialize_ret, "Can not get msg, msg is null and deserialize failed.");

        msg_wrapper.msg_cache_ptr = std::move(msg_cache_ptr);
        msg_wrapper.msg_ptr = msg_wrapper.msg_cache_ptr.get();
        return;
    }

    throw ibmw::common::util::IbmwException("Can not get msg, msg is null and can not deserialize from cache.");
}

inline bool TryCheckMsg(MessageFrame& msg_wrapper) noexcept
{
    try {
        CheckMsg(msg_wrapper);
        return true;
    } catch (...) {
        return false;
    }
}

inline std::shared_ptr<ibmw::util::BufferArrayView> SerializeMsgWithCache(MessageFrame& msg_wrapper,
                                                                          std::string_view serialization_type)
{
    auto& serialization_cache = msg_wrapper.serialization_cache;
    const auto& info = msg_wrapper.info;

    auto finditr = serialization_cache.find(serialization_type);
    if (finditr != serialization_cache.end()) {
        return finditr->second;
    }

    CheckMsg(msg_wrapper);

    auto buffer_array_ptr = std::make_unique<ibmw::util::BufferArray>();
    bool serialize_ret = info.msg_type_support_ref.Serialize(serialization_type, msg_wrapper.msg_ptr,
                                                             buffer_array_ptr->AllocatorNativeHandle(),
                                                             buffer_array_ptr->BufferArrayNativeHandle());

    MW_ASSERT(serialize_ret, "Serialize failed.");

    auto* ptr = buffer_array_ptr.get();
    auto buffer_array_view_ptr = std::shared_ptr<ibmw::util::BufferArrayView>(
        new ibmw::util::BufferArrayView(*ptr),
        [buffer_array_ptr{std::move(buffer_array_ptr)}](const auto* ptr) { delete ptr; });

    serialization_cache.emplace(serialization_type, buffer_array_view_ptr);

    return buffer_array_view_ptr;
}

inline std::shared_ptr<ibmw::util::BufferArrayView> TrySerializeMsgWithCache(
    MessageFrame& msg_wrapper, std::string_view serialization_type) noexcept
{
    try {
        return SerializeMsgWithCache(msg_wrapper, serialization_type);
    } catch (...) {
        return {};
    }
}

} // namespace ibmw::runtime::core::transport
