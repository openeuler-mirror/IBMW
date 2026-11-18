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

// Symbols of the libibmw_selfdev_coro shared library. The library holds the
// one thread_local slot that Task's synchronous-completion handoff relies on
// (see task.h) and the process-wide StartDetached scope (start_detached.h);
// it must stay a single shared object so that every DSO of a process
// (including modules loaded with RTLD_DEEPBIND, or linked with -Bsymbolic /
// version scripts) uses the same slot and scope. Only symbols marked
// IBMW_SELFDEV_CORO_API are exported (src/libibmw_selfdev_coro.map).
#define IBMW_SELFDEV_CORO_API __attribute__((visibility("default")))

// For await_suspend bodies that keep running after publishing the coroutine
// handle: keeps their locals on their own stack frame. Clang before 19 may
// place the locals of an await_suspend inlined into the coroutine in the
// coroutine frame, which another thread may already have destroyed.
#define IBMW_SELFDEV_CORO_NOINLINE __attribute__((noinline))

// Calls from other DSOs into Start()/Finish() (two per co_await): GCC's noplt
// calls through the GOT directly instead of through a PLT stub.
#if defined(__has_attribute)
  #if __has_attribute(noplt)
    #define IBMW_SELFDEV_CORO_NOPLT __attribute__((noplt))
  #endif
#endif
#if !defined(IBMW_SELFDEV_CORO_NOPLT)
  #define IBMW_SELFDEV_CORO_NOPLT
#endif
