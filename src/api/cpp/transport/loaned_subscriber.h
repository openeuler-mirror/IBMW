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

// LoanedSubscriber<T> - typed receiver-side counterpart of LoanedSample<T>
// (Phase 7 §7.3 §U).
// Design
// ------
// LoanedSubscriber<T> is the user-level zero-copy receive fast lane.
// Like LoanedSample<T> on the publisher side, it talks to a thin
// transport reference (ReceiverRef) and the dispatcher routes the
// AttachLoaned() call to the first driver that supports zero-copy
// receive for the (topic, msg_type) pair. SHM-capable transport
// drivers override TransportDriver::AttachLoaned and feed the user's
// typed callback with a const-reference to the shared chunk payload
// directly — no MessageFrame, no deserialization, no filter chain,
// symmetric with the publisher Loan() fast lane.
// The wrapper is intentionally driver-agnostic: it talks only to
// ReceiverRef, whose vtable is filled by ReceiverAccess and ultimately
// routes to the dispatcher's AttachLoaned op (see
// transport_driver_dispatcher_ops.cpp). A driver that cannot deliver
// zero-copy receive for the topic causes Attach() to return false. The API
// does not silently replace zero-copy delivery with OnMessage.
// Typical use
// -----------
//   auto subscriber = core_.GetTransport().GetSubscriber("hello_topic");
//   bool ok = ibmw::transport::LoanedSubscriber<MyPodMsg>::Attach(
//       subscriber, "hello_topic_msg",
//       [this](const MyPodMsg& msg) {
//         // direct read from the SHM chunk; pointer dies after this
//         // callback returns, do NOT retain.
//         process(msg);
//       });
//   MW_REQUIRE(ok, "zero-copy receive is unavailable");
// Constraints
// -----------
// * T must be trivially copyable (raw POD layout in the SHM chunk).
// * Callback runs on the SHM driver's listener thread; keep it short
//   and lock-free.
// * Callback MUST NOT retain the const T& past return.
// * Variable-size payloads (flexible-array-suffix layouts) are
//   supported via AttachBytes() which delivers (const T&, size_t bytes).

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "c/transport/transport_handle_base.h"
#include "c/transport/transport_context_base.h"
#include "base/log_util.h"
#include "cpp/transport/transport_handle.h"

namespace ibmw::transport {

namespace details {
// Receives the error reports of LoanedSubscriber callbacks; tests may
// replace its functions.
inline ibmw::common::util::LoggerWrapper& LoanedCallbackErrorLogger()
{
    static ibmw::common::util::LoggerWrapper logger;
    return logger;
}

// Runs a user callback inside the noexcept C-ABI bridge of one subscription.
// An exception is reported (at most once per second per subscription, so a
// callback that always throws cannot flood the log) and the sample is
// dropped (API-031). The normal path costs nothing extra.
class LoanedCallbackGuard {
public:
    explicit LoanedCallbackGuard(std::string_view msgType) : msg_type_(msgType) {}

    template <class F>
    void Invoke(F&& f) noexcept
    {
        try {
            std::forward<F>(f)();
        } catch (const std::exception& e) {
            Report(e.what());
        } catch (...) {
            Report("unknown exception");
        }
    }

private:
    void Report(const char* what) noexcept
    {
        try {
            const auto nowMs = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                        std::chrono::steady_clock::now().time_since_epoch())
                                                        .count());
            auto next = next_report_ms_.load(std::memory_order_relaxed);
            if (nowMs < next ||
                !next_report_ms_.compare_exchange_strong(next, nowMs + 1000, std::memory_order_relaxed)) {
                return;
            }
            MW_LOG(LoanedCallbackErrorLogger(), ibmw::common::util::kLogLevelError,
                   "LoanedSubscriber callback for '{}' threw: {}; the sample was dropped.", msg_type_, what);
        } catch (...) {
            // Error reporting is best effort and must not throw into the transport.
        }
    }

    const std::string msg_type_;
    std::atomic<int64_t> next_report_ms_{0};
};
} // namespace details

template <typename T>
class LoanedSubscriber {
    static_assert(std::is_trivially_copyable_v<T>, "LoanedSubscriber<T> requires T to be trivially copyable.");

public:
    // Fixed-size typed callback: receives a reference into the loaned
    // payload region. Pointer dies when the callback returns.
    using TypedCallback = std::function<void(const T& msg)>;

    // Variable-size typed callback: extra `size_t` is the loan-time
    // payload size (>= sizeof(T)) so users can iterate trailing bytes.
    using TypedCallbackBytes = std::function<void(const T& msg, size_t size)>;

    using RetainedCallback = std::function<void(const T& msg, size_t size, ReceivedLoan loan)>;

    // Attach a typed zero-copy receive callback to the named topic+type.
    // Returns true if a driver claimed the loan path (typically a SHM
    // transport); false if no driver supports zero-copy receive for this
    // topic+type binding. The receiver remains attached for the lifetime
    // of the dispatcher (Init->Shutdown); the framework owns the
    // bookkeeping.
    static bool Attach(ReceiverRef receiver, std::string_view msgType, TypedCallback cb) noexcept
    {
        try {
            if (!receiver) {
                return false;
            }
            auto cbHolder = std::move(cb);

            // C ABI loan callback signature:
            //   void(ctx_ptr, payload_ptr, payload_size, release_callback)
            // We bridge it into TypedCallback after a sizeof(T) sanity check.
            LoanedMessageCallback bridged(
                [cbHolder = std::move(cbHolder), guard = std::make_shared<details::LoanedCallbackGuard>(msgType)](
                    const ibmw_transport_context_base_t*, const void* payloadPtr, size_t payloadSize,
                    ibmw_function_base_t*) {
                    if (payloadPtr == nullptr || payloadSize < sizeof(T)) {
                        return;
                    }
                    // Public callback boundary: user exceptions must not cross the
                    // noexcept Function invoker used by the C ABI bridge.
                    guard->Invoke([&cbHolder, &payloadPtr] { cbHolder(*static_cast<const T*>(payloadPtr)); });
                });

            // msg_type_support is required by the dispatcher for symmetry with
            // OnMessage. Drivers that can do zero-copy receive (SHM transports)
            // ignore it (POD URL is keyed on (topic, msg_type) string only).
            // Pass the generic POD type-support so the call signature matches.
            return receiver.AttachLoaned(GetPodTypeSupport(msgType), std::move(bridged));
        } catch (...) {
            return false;
        }
    }

    // Variable-size variant: callback is invoked with (T const&,
    // payload_size). Useful for flexible-array-suffix layouts where T
    // sits at offset 0 followed by trailing bytes.
    static bool AttachBytes(ReceiverRef receiver, std::string_view msgType, TypedCallbackBytes cb) noexcept
    {
        try {
            if (!receiver) {
                return false;
            }
            auto cbHolder = std::move(cb);

            LoanedMessageCallback bridged(
                [cbHolder = std::move(cbHolder), guard = std::make_shared<details::LoanedCallbackGuard>(msgType)](
                    const ibmw_transport_context_base_t*, const void* payloadPtr, size_t payloadSize,
                    ibmw_function_base_t*) {
                    if (payloadPtr == nullptr || payloadSize < sizeof(T)) {
                        return;
                    }
                    // See Attach(): this bridge is a noexcept callback boundary.
                    guard->Invoke([&cbHolder, &payloadPtr, &payloadSize] {
                        cbHolder(*static_cast<const T*>(payloadPtr), payloadSize);
                    });
                });

            return receiver.AttachLoaned(GetPodTypeSupport(msgType), std::move(bridged));
        } catch (...) {
            return false;
        }
    }

    static bool AttachLeaseBytes(ReceiverRef receiver, std::string_view msgType, RetainedCallback cb,
                                 LoanedSubscription* outSubscription, RetainedLoanOptions options) noexcept
    {
        try {
            if (!receiver || !cb || outSubscription == nullptr || options.max_outstanding == 0) {
                return false;
            }

            LoanedMessageCallback bridged(
                [cbHolder = std::move(cb), guard = std::make_shared<details::LoanedCallbackGuard>(msgType)](
                    const ibmw_transport_context_base_t*, const void* payloadPtr, size_t payloadSize,
                    ibmw_function_base_t* releaseCallback) {
                    ReceivedLoan loan(payloadPtr, payloadSize, releaseCallback);
                    if (payloadPtr == nullptr || payloadSize < sizeof(T)) {
                        return;
                    }
                    // Local/moved ReceivedLoan destruction releases exactly once.
                    guard->Invoke([&cbHolder, &payloadPtr, &payloadSize, &loan] {
                        cbHolder(*static_cast<const T*>(payloadPtr), payloadSize, std::move(loan));
                    });
                });

            return receiver.AttachLoanedRetained(GetPodTypeSupport(msgType), std::move(bridged), outSubscription,
                                                 options);
        } catch (...) {
            return false;
        }
    }

private:
    // The loan fast lane is keyed on (topic, msg_type) strings only: SHM-capable
    // drivers that override AttachLoaned do not deserialize the payload. The
    // dispatcher still keeps the type support in every driver's handler info,
    // so each (T, msg_type) gets a complete one that lives for the process
    // (API-030). POD payloads are never serialized: those ops report failure.
    static const ibmw_type_support_base_t* GetPodTypeSupport(std::string_view msgType)
    {
        struct Entry {
            std::string name;
            ibmw_type_support_base_t base;
        };
        static std::mutex mutex;
        // Leaked on purpose: drivers may use the pointers during static destruction.
        static auto& entries = *new std::map<std::string, std::unique_ptr<Entry>, std::less<>>();

        // Built before the lookup so an unrepresentable name throws first.
        std::string name(msgType);
        std::lock_guard lock(mutex);
        auto itr = entries.find(name);
        if (itr == entries.end()) {
            auto entry = std::make_unique<Entry>(Entry{.name = std::move(name), .base = kPodTypeSupportOps});
            entry->base.ctx = &entry->name;
            itr = entries.emplace(entry->name, std::move(entry)).first;
        }
        return &itr->second->base;
    }

    static constexpr ibmw_type_support_base_t kPodTypeSupportOps{
        .type_name = [](void* ctx) -> ibmw_string_view_t {
            const auto* name = static_cast<const std::string*>(ctx);
            return ibmw_string_view_t{name->data(), name->size()};
        },
        .create = [](void*) -> void* {
            if constexpr (std::is_default_constructible_v<T>) {
                return new (std::nothrow) T();
            } else {
                return nullptr;
            }
        },
        .destroy = [](void*, void* msg) { delete static_cast<T*>(msg); },
        .copy = [](void*, const void* from,
                   void* to) { std::copy_n(static_cast<const char*>(from), sizeof(T), static_cast<char*>(to)); },
        .move = [](void*, void* from,
                   void* to) { std::copy_n(static_cast<const char*>(from), sizeof(T), static_cast<char*>(to)); },
        .serialize = [](void*, ibmw_string_view_t, const void*, const ibmw_buffer_array_allocator_t*,
                        ibmw_buffer_array_t*) -> bool { return false; },
        .deserialize = [](void*, ibmw_string_view_t, ibmw_buffer_array_view_t, void*) -> bool { return false; },
        .serialization_types_supported_num = [](void*) -> size_t { return 0; },
        .serialization_types_supported_list = [](void*) -> const ibmw_string_view_t* { return nullptr; },
        .custom_type_support_ptr = [](void*) -> const void* { return nullptr; },
        .msg_min_size = sizeof(T),
        .ctx = nullptr};
};

} // namespace ibmw::transport
