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

  #include <exec/async_scope.hpp>

namespace ibmw::co {

// unifex::async_scope spells "wait until all work is done" complete(); this
// keeps that spelling without a macro that rewrites every `complete` token in
// the including translation units (API-046).
class AsyncScope : public exec::async_scope {
 public:
  [[nodiscard]] auto complete() noexcept { return on_empty(); }
};

}  // namespace ibmw::co

#elif defined(IBMW_EXECUTOR_USE_SELFDEV_CORO)

  #include "ibmw_selfdev/coro/async_scope.h"

namespace ibmw::co {

using AsyncScope = ibmw::selfdev::coro::AsyncScope;

}  // namespace ibmw::co

#else

  #include <unifex/async_scope.hpp>

namespace ibmw::co {

using AsyncScope = unifex::async_scope;

}  // namespace ibmw::co

#endif
