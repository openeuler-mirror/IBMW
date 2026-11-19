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

// CO-17 host library: defines the Task that the module awaits.

#include "ibmw_selfdev/coro/task.h"

#define DSO_EXPORT __attribute__((visibility("default")))

namespace coro_dso {

// Completes synchronously; its final awaiter runs in this DSO's code.
DSO_EXPORT ibmw::selfdev::coro::Task<int> HostChild()
{
    co_return 1;
}

} // namespace coro_dso

extern "C" DSO_EXPORT void* CoroDsoHostSlot()
{
    return &ibmw::selfdev::coro::detail::CurrentStartRecord();
}
