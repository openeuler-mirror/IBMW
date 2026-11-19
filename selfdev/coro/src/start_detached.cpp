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

#include "ibmw_selfdev/coro/start_detached.h"

#include "ibmw_selfdev/coro/sync_wait.h"

namespace ibmw::selfdev::coro::detail {

// Defined here, not inline in the header: one process-wide scope for every
// DSO (an inline function-local static is duplicated per DSO under
// RTLD_DEEPBIND / -Bsymbolic, and is an STB_GNU_UNIQUE symbol with GCC).
AsyncScope& DetachedScope() noexcept
{
    struct Holder {
        AsyncScope scope;
        // Exit-time destruction: closes the scope (later StartDetached calls return
        // false and drop their work) and waits for all detached work.
        ~Holder() { SyncWait(scope.cleanup()); }
    };
    static Holder holder;
    return holder.scope;
}

} // namespace ibmw::selfdev::coro::detail
