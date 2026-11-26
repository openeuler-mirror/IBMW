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

#include "cpp/service/rpc_co_filter.h"
#include "normal_rpc_co_server_module/global.h"

namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_co_server_module {

inline co::Task<ibmw::rpc::Status> TimeCostLogServerFilter(ibmw::rpc::ContextRef ctx, const void* reqPtr, void* rspPtr,
                                                           const ibmw::rpc::CoRpcHandle& next)
{
    auto beginTime = std::chrono::steady_clock::now();
    const auto& status = co_await next(ctx, reqPtr, rspPtr);
    auto endTime = std::chrono::steady_clock::now();

    MW_INFO("Svr rpc time cost {} us",
            std::chrono::duration_cast<std::chrono::microseconds>(endTime - beginTime).count());

    co_return status;
}

} // namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_co_server_module
