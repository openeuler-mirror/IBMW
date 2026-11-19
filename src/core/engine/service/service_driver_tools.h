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

#include "engine/service/service_message_frame.h"

namespace ibmw::runtime::core::service {

inline std::shared_ptr<ibmw::util::BufferArrayView> SerializeReqWithCache(ServiceMessageFrame& invokeWrapper,
                                                                          std::string_view serializationType)
{
    const auto& info = invokeWrapper.info;
    auto& reqSerializationCache = invokeWrapper.req_serialization_cache;

    auto findItr = reqSerializationCache.find(serializationType);
    if (findItr != reqSerializationCache.end()) {
        return findItr->second;
    }

    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>();
    bool serializeRet = info.req_type_support_ref.Serialize(serializationType, invokeWrapper.req_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());

    MW_ASSERT(serializeRet, "Serialize failed.");

    auto* ptr = bufferArrayPtr.get();
    auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
        new ibmw::util::BufferArrayView(*ptr),
        [bufferArrayPtr{std::move(bufferArrayPtr)}](const auto* ptr) { delete ptr; });

    reqSerializationCache.emplace(serializationType, bufferArrayViewPtr);

    return bufferArrayViewPtr;
}

inline std::shared_ptr<ibmw::util::BufferArrayView> TrySerializeReqWithCache(
    ServiceMessageFrame& invokeWrapper, std::string_view serializationType) noexcept
{
    try {
        return SerializeReqWithCache(invokeWrapper, serializationType);
    } catch (...) {
        return {};
    }
}

inline std::shared_ptr<ibmw::util::BufferArrayView> SerializeRspWithCache(ServiceMessageFrame& invokeWrapper,
                                                                          std::string_view serializationType)
{
    const auto& info = invokeWrapper.info;
    auto& rspSerializationCache = invokeWrapper.rsp_serialization_cache;

    auto findItr = rspSerializationCache.find(serializationType);
    if (findItr != rspSerializationCache.end()) {
        return findItr->second;
    }

    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>();
    bool serializeRet = info.rsp_type_support_ref.Serialize(serializationType, invokeWrapper.rsp_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());

    MW_ASSERT(serializeRet, "Serialize failed.");

    auto* ptr = bufferArrayPtr.get();
    auto bufferArrayViewPtr = std::shared_ptr<ibmw::util::BufferArrayView>(
        new ibmw::util::BufferArrayView(*ptr),
        [bufferArrayPtr{std::move(bufferArrayPtr)}](const auto* ptr) { delete ptr; });

    rspSerializationCache.emplace(serializationType, bufferArrayViewPtr);

    return bufferArrayViewPtr;
}

inline std::shared_ptr<ibmw::util::BufferArrayView> TrySerializeRspWithCache(
    ServiceMessageFrame& invokeWrapper, std::string_view serializationType) noexcept
{
    try {
        return SerializeRspWithCache(invokeWrapper, serializationType);
    } catch (...) {
        return {};
    }
}

inline void CallResultCallback(ServiceMessageFrame& invokeWrapper, ibmw::rpc::Status status)
{
    auto callback = std::move(invokeWrapper.callback);
    invokeWrapper.callback = nullptr;
    if (callback) {
        callback(status);
    }
}

} // namespace ibmw::runtime::core::service
