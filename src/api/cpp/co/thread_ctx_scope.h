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

#include <utility>

#include "cpp/context/details/thread_context.h"

namespace ibmw::co::details {

// Thread context for resuming a coroutine on an executor's thread: sets
// g_thread_ctx.exe to that executor and restores the thread's whole previous
// context on destruction, also when resume() throws (a coroutine type whose
// unhandled_exception rethrows). Only exe is set: ctx_ptr and
// active_rpc_context stay what the worker thread has, so code after co_await
// that needs the module context (GetCurrentContext()) calls
// Context::LetMe() first. Used by the coroutine resumers of
// co::IbmwExecutor (ibmw_context.h) and of CallAwaitable (rpc_handle.h).
class ThreadCtxScope {
public:
    explicit ThreadCtxScope(const ibmw::executor::ExecutorHandle& exe) : previous_(ibmw::context::details::g_thread_ctx)
    {
        ibmw::context::details::g_thread_ctx.exe = exe;
    }
    ~ThreadCtxScope() { ibmw::context::details::g_thread_ctx = std::move(previous_); }

    ThreadCtxScope(const ThreadCtxScope&) = delete;
    ThreadCtxScope& operator=(const ThreadCtxScope&) = delete;

private:
    ibmw::context::details::ThreadContext previous_;
};

} // namespace ibmw::co::details
