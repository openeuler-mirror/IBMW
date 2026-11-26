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

#include <any>
#include "cpp/service/rpc_context.h"
#include "cpp/util/function.h"
#include "c/service/rpc_handle_base.h"

namespace ibmw::context {

enum class RpcState : uint32_t {
    kOn = 0,
    kOff,
};

struct RpcResource {
    std::any call_f;
    std::any serve_f;
    std::string func_name;
};

} // namespace ibmw::context
