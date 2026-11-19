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
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>

#include <vector>

#include "base/ibmw_config.h"
#include "cpp/executor/executor.h"

#if defined(IBMW_SELFDEV_CONCURRENT)
#include "ibmw_selfdev/concurrent/concurrent_hash_map.h"
#else
#include "tbb/concurrent_hash_map.h"
#endif

namespace ibmw::runtime::core::util {

// Start of a request id sequence: not predictable from outside, so an
// injected answer has to guess it (ids on the wire are 32-bit).
inline uint32_t RandomReqIdStart() noexcept
{
    try {
        return std::random_device{}();
    } catch (...) {
        return static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    }
}

template <typename MsgRecorder>
class RpcClientTool {
public:
    using TimeoutHandle = std::function<void(MsgRecorder&&)>;

public:
    RpcClientTool() : state_(std::make_shared<State>()) {}
    ~RpcClientTool() = default;

    RpcClientTool(const RpcClientTool&) = delete;
    RpcClientTool& operator=(const RpcClientTool&) = delete;

    void RegisterTimeoutExecutor(ibmw::executor::ExecutorHandle timeoutExecutor)
    {
        if (!timeoutExecutor.SupportsTimedDispatch()) {
            throw std::runtime_error("Timeout executor do not support timer schedule.");
        }

        timeout_executor_ = timeoutExecutor;
    }

    void RegisterTimeoutHandle(const TimeoutHandle& timeoutHandle) { state_->timeout_handle = timeoutHandle; }

    // False, leaving `msgRecorder` alone, when req_id is taken or after
    // AbandonAll() (nothing would complete the record then).
    bool Record(uint32_t reqId, std::chrono::nanoseconds timeout, MsgRecorder&& msgRecorder)
    {
        if (state_->closed.load(std::memory_order_relaxed)) [[unlikely]] {
            return false;
        }
#if defined(IBMW_SELFDEV_CONCURRENT)
        bool ret = state_->client_msg_recorder_map.Emplace(reqId, std::move(msgRecorder));
#else
        bool ret = state_->client_msg_recorder_map.emplace(reqId, std::move(msgRecorder));
#endif

        if (!ret) [[unlikely]] {
            return false;
        }

        if (timeout_executor_) {
            // The timeout task only holds a weak reference to the record map: it
            // is a no-op once the tool is destroyed, and a task that already
            // locked the state keeps it alive while it runs (no check-then-use
            // race with the destructor).
            std::weak_ptr<State> weakState = state_;
            try {
                timeout_executor_.DispatchAfter(timeout, [weakState = std::move(weakState), reqId]() {
                    auto state = weakState.lock();
                    if (!state) [[unlikely]] {
                        return;
                    }

                    // Pairs with AbandonAll(): either it sees this task or the task sees
                    // the closed flag (the counter lives on the timeout path only).
                    TimeoutTaskGuard running(*state);
                    if (state->closed.load()) [[unlikely]] {
                        return;
                    }

                    auto msgRecorderOp = state->Take(reqId);
                    if (msgRecorderOp && state->timeout_handle) [[unlikely]] {
                        InTimeoutHandle inHandle(*state);
                        state->timeout_handle(std::move(*msgRecorderOp));
                    }
                });
            } catch (...) {
                // A record without its timeout would never end: give it back, the
                // caller reports the call as failed.
                state_->Take(reqId);
                return false;
            }
        }

        return true;
    }

    // For a failed Record(): the id is taken by a call still pending after a wrap
    // of the 32-bit ids, so try the next ones. Out of line, Record() stays the only
    // cost of a normal call. `reqId` is the id recorded under on success.
    template <typename NextId>
    [[gnu::noinline, gnu::cold]] bool RetryRecord(uint32_t& reqId, std::chrono::nanoseconds timeout,
                                                  const MsgRecorder& msgRecorder, NextId&& nextId)
    {
        for (int retry = 0; retry < 8; ++retry) {
            reqId = nextId();
            if (Record(reqId, timeout, MsgRecorder(msgRecorder))) {
                return true;
            }
        }
        return false;
    }

    std::optional<MsgRecorder> GetRecord(uint32_t reqId) { return state_->Take(reqId); }

    // Takes the record only if `matches(record)`: an answer that does not
    // belong to the call (e.g. arrived for another function) leaves it pending.
    template <typename Pred>
    std::optional<MsgRecorder> GetRecordIf(uint32_t reqId, Pred&& matches)
    {
        return state_->TakeIf(reqId, std::forward<Pred>(matches));
    }

    // Hands every remaining record to `handle` exactly once, so no call is
    // dropped without a result; an exception from `handle` only affects its
    // own record. Later timeouts are no-ops and timeout tasks still running
    // are waited for; called from this tool's timeout handle (a timeout that
    // shuts the driver down) it does not wait for that task itself. It must
    // not be called from another timeout task of this tool.
    // Known limitation: concurrent Record()/GetRecord() calls are not
    // synchronized with this (the map is iterated). Call it once no new calls
    // are taken (Shutdown or the driver destructor); the service dispatcher
    // does not yet drain in-flight Call()s (pre-existing, tracked separately).
    void AbandonAll(const TimeoutHandle& handle) noexcept
    {
        state_->closed.store(true);
        const int self = InTimeoutHandle::Current() == state_.get() ? 1 : 0;
        while (state_->running_timeout_tasks.load() != self) {
            std::this_thread::yield();
        }

#if defined(IBMW_SELFDEV_CONCURRENT)
        // handle runs outside the shard locks: collect the ids, then take each.
        auto complete = [this, &handle](uint32_t reqId) {
            auto msgRecorderOp = state_->Take(reqId);
            if (!msgRecorderOp) {
                return;
            }
            try {
                handle(std::move(*msgRecorderOp));
            } catch (...) {
                // A failing user handler must not stop the client; the call is finished.
            }
        };
        std::vector<uint32_t> reqIds;
        try {
            state_->client_msg_recorder_map.ForEach(
                [&reqIds](uint32_t reqId, const MsgRecorder&) { reqIds.push_back(reqId); });
        } catch (...) {
            // Out of memory: find the records one at a time instead (a full scan
            // each, cold path). Record() fails once closed; the bound is a
            // backstop.
            reqIds.clear();
            for (size_t left = state_->client_msg_recorder_map.Size(); left > 0; --left) {
                std::optional<uint32_t> any;
                state_->client_msg_recorder_map.ForEach([&any](uint32_t reqId, const MsgRecorder&) {
                    if (!any) {
                        any = reqId;
                    }
                });
                if (!any) {
                    break;
                }
                complete(*any);
            }
        }
        for (uint32_t reqId : reqIds) {
            complete(reqId);
        }
        state_->client_msg_recorder_map.Clear();
#else
        for (auto& item : state_->client_msg_recorder_map) {
            try {
                handle(std::move(item.second));
            } catch (...) {
                // A failing user handler must not stop the cleanup of the other calls.
            }
        }
        state_->client_msg_recorder_map.clear();
#endif
    }

private:
#if defined(IBMW_SELFDEV_CONCURRENT)
    using ClientMsgRecorderMap = ibmw::selfdev::concurrent::ConcurrentHashMap<uint32_t, MsgRecorder>;
    // Few requests are in flight per client and every client has its own map:
    // 64 shards keep the shard headers at ~8 KiB per client instead of the
    // default ~64 KiB.
    static constexpr size_t kRecorderShards = 64;
#else
    using ClientMsgRecorderMap = tbb::concurrent_hash_map<uint32_t, MsgRecorder>;
#endif

    struct State {
        TimeoutHandle timeout_handle;
#if defined(IBMW_SELFDEV_CONCURRENT)
        ClientMsgRecorderMap client_msg_recorder_map{kRecorderShards};
#else
        ClientMsgRecorderMap client_msg_recorder_map;
#endif
        std::atomic<bool> closed{false};
        std::atomic<int> running_timeout_tasks{0};

#if defined(IBMW_SELFDEV_CONCURRENT)
        // Find and erase under one shard lock: a timeout racing the response for
        // the same req_id gets the record exactly once.
        std::optional<MsgRecorder> Take(uint32_t reqId) { return client_msg_recorder_map.Take(reqId); }

        template <typename Pred>
        std::optional<MsgRecorder> TakeIf(uint32_t reqId, Pred&& matches)
        {
            return client_msg_recorder_map.TakeIf(reqId, std::forward<Pred>(matches));
        }
#else
        std::optional<MsgRecorder> Take(uint32_t reqId)
        {
            typename ClientMsgRecorderMap::accessor ac;
            bool findRet = client_msg_recorder_map.find(ac, reqId);

            if (!findRet) [[unlikely]] {
                return {};
            }

            auto result = std::make_optional<MsgRecorder>(std::move(ac->second));

            client_msg_recorder_map.erase(ac);

            return result;
        }

        // Take() for records that satisfy `matches` only (kept separate so that
        // the plain Take() stays as it is).
        template <typename Pred>
        std::optional<MsgRecorder> TakeIf(uint32_t reqId, Pred&& matches)
        {
            typename ClientMsgRecorderMap::accessor ac;
            bool findRet = client_msg_recorder_map.find(ac, reqId);

            if (!findRet || !matches(std::as_const(ac->second))) [[unlikely]] {
                return {};
            }

            auto result = std::make_optional<MsgRecorder>(std::move(ac->second));

            client_msg_recorder_map.erase(ac);

            return result;
        }
#endif
    };

    class TimeoutTaskGuard {
    public:
        explicit TimeoutTaskGuard(State& state) noexcept : state_(state) { state_.running_timeout_tasks.fetch_add(1); }
        ~TimeoutTaskGuard() { state_.running_timeout_tasks.fetch_sub(1, std::memory_order_release); }
        TimeoutTaskGuard(const TimeoutTaskGuard&) = delete;
        TimeoutTaskGuard& operator=(const TimeoutTaskGuard&) = delete;

    private:
        State& state_;
    };

    // Marks the thread while it runs a timeout handle; only a timeout that
    // fires pays for it.
    class InTimeoutHandle {
    public:
        explicit InTimeoutHandle(const State& state) noexcept : outer_(current_) { current_ = &state; }
        ~InTimeoutHandle() { current_ = outer_; }
        InTimeoutHandle(const InTimeoutHandle&) = delete;
        InTimeoutHandle& operator=(const InTimeoutHandle&) = delete;

        static const State* Current() noexcept { return current_; }

    private:
        static inline thread_local const State* current_ = nullptr;
        const State* outer_;
    };

    std::shared_ptr<State> state_;

    ibmw::executor::ExecutorHandle timeout_executor_;
};

} // namespace ibmw::runtime::core::util
