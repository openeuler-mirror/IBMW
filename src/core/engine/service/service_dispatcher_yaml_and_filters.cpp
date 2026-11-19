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

// Built-in debug-log RPC filter registration.

#include "engine/service/service_dispatcher.h"
#include "engine/service/service_driver_tools.h"
#include "engine/transport/internal/debug_log_format.h"

namespace ibmw::runtime::core::service {

namespace {
// Pull the framework-internal debug-log format anchor.
// Same value as transport_bus.cpp; single point of definition lives in the
// transport/internal header to avoid re-introducing literal coupling.
using ::ibmw::runtime::core::transport::internal::kDebugLogSerializationFormat;
} // namespace

void ServiceDispatcher::LogClientCallResult(ServiceMessageFrame& frame, ibmw::rpc::Status status)
{
    if (!status.OK()) {
        MW_WARN("Service client get rpc error ret. func name: {}, status: {}", frame.info.func_name, status.ToString());
        return;
    }
    auto bufPtr = TrySerializeRspWithCache(frame, kDebugLogSerializationFormat);

    if (bufPtr) {
        auto rspStr = bufPtr->JoinToString();

        MW_INFO("Service client get rpc ret. func name: {}, status: {}, rsp: {}", frame.info.func_name,
                status.ToString(), rspStr);
    } else {
        MW_INFO("Service client get rpc ret. func name: {}, status: {}", frame.info.func_name, status.ToString());
    }
}

void ServiceDispatcher::LogServerCallResult(ServiceMessageFrame& frame, ibmw::rpc::Status status)
{
    if (!status.OK()) {
        MW_WARN("Service server get rpc error ret. func name: {}, status: {}", frame.info.func_name, status.ToString());
        return;
    }
    auto bufPtr = TrySerializeRspWithCache(frame, kDebugLogSerializationFormat);

    if (bufPtr) {
        auto rspStr = bufPtr->JoinToString();

        MW_INFO("Service server get rpc ret. func name: {}, status: {}, rsp: {}", frame.info.func_name,
                status.ToString(), rspStr);
    } else {
        MW_INFO("Service server get rpc ret. func name: {}, status: {}", frame.info.func_name, status.ToString());
    }
}

void ServiceDispatcher::DebugLogClientCall(const std::shared_ptr<ServiceMessageFrame>& ptr, FrameworkAsyncRpcHandle&& h)
{
    auto bufPtr = TrySerializeReqWithCache(*ptr, kDebugLogSerializationFormat);

    if (bufPtr) {
        auto reqStr = bufPtr->JoinToString();

        MW_INFO("Service client start new service call. func name: {}, context: {}, req: {}", ptr->info.func_name,
                ptr->ctx_ref.ToString(), reqStr);
    } else {
        MW_INFO("Service client start new service call. func name: {}, context: {}", ptr->info.func_name,
                ptr->ctx_ref.ToString());
    }

    // Weak capture: a strong one would make the frame own itself and leak
    // it when a driver drops the call.
    ptr->callback = [this, frameWeak{std::weak_ptr<ServiceMessageFrame>(ptr)},
                     callback{std::move(ptr->callback)}](ibmw::rpc::Status status) {
        auto frame = frameWeak.lock();
        if (!frame) [[unlikely]] {
            callback(status);
            return;
        }
        LogClientCallResult(*frame, status);

        callback(status);
    };

    h(ptr);
}

void ServiceDispatcher::DebugLogServerCall(const std::shared_ptr<ServiceMessageFrame>& ptr, FrameworkAsyncRpcHandle&& h)
{
    auto bufPtr = TrySerializeReqWithCache(*ptr, kDebugLogSerializationFormat);

    if (bufPtr) {
        auto reqStr = bufPtr->JoinToString();

        MW_INFO("Service server start new service call. func name: {}, context: {}, req: {}", ptr->info.func_name,
                ptr->ctx_ref.ToString(), reqStr);
    } else {
        MW_INFO("Service server start new service call. func name: {}, context: {}", ptr->info.func_name,
                ptr->ctx_ref.ToString());
    }

    ptr->callback = [this, ptr, callback{std::move(ptr->callback)}](ibmw::rpc::Status status) {
        LogServerCallResult(*ptr, status);

        callback(status);
    };

    h(ptr);
}

void ServiceDispatcher::RegisterDebugLogFilter()
{
    RegisterClientFilter("debug_log", [this](const std::shared_ptr<ServiceMessageFrame>& ptr,
                                             FrameworkAsyncRpcHandle&& h) { DebugLogClientCall(ptr, std::move(h)); });

    RegisterServerFilter("debug_log", [this](const std::shared_ptr<ServiceMessageFrame>& ptr,
                                             FrameworkAsyncRpcHandle&& h) { DebugLogServerCall(ptr, std::move(h)); });
}

} // namespace ibmw::runtime::core::service
