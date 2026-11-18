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

#include "base/ibmw_config.h"

#if defined(IBMW_EXECUTOR_USE_STDEXEC)

  #include <stdexec/execution.hpp>

namespace ibmw::co {

inline constexpr auto& Then = stdexec::then;

}  // namespace ibmw::co

#elif defined(IBMW_EXECUTOR_USE_SELFDEV_CORO)

  #include "ibmw_selfdev/coro/then.h"

namespace ibmw::co {

// Supports both Then(awaitable, f) and the pipe form `awaitable | Then(f)`.
inline constexpr auto& Then = ibmw::selfdev::coro::Then;

}  // namespace ibmw::co

#else

  #include <unifex/then.hpp>

namespace ibmw::co {

inline constexpr auto& Then = unifex::then;

}  // namespace ibmw::co

#endif
