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

#include "base/source_location.h"

namespace ibmw::context {

class Context;

class OpBase {
 protected:
  OpBase(Context& ctx, ibmw::common::util::SourceLocation loc) noexcept
      : ctx_(ctx), loc_(loc) {}

  Context& ctx_;
  ibmw::common::util::SourceLocation loc_;
};

}  // namespace ibmw::context
