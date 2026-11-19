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

#include <c/util/type_support_base.h>
#include <cpp/transport/transport_handle.h>
#include <cpp/co/task.h>
#include <cpp/context/details/concepts.h>
#include <cpp/util/function.h>

#include <cassert>
#include <memory>

namespace ibmw::context::details {

template <class T>
std::shared_ptr<const T> MakeSharedMessage(const void* msgRawPtr, ibmw_function_base_t* releaseCallbackBase)
{
    ibmw::transport::SubscriberReleaseCallback releaseCallback(releaseCallbackBase);
    return std::shared_ptr<const T>(static_cast<const T*>(msgRawPtr), [releaseCallback = std::move(releaseCallback)](
                                                                          const T*) mutable { releaseCallback(); });
}
} // namespace ibmw::context::details

namespace ibmw {

template <typename T>
struct MessageTypeSupportTraits {
    static const ibmw_type_support_base_t* Get()
    {
        static_assert(std::is_same_v<T, void>,
                      "GetMessageTypeSupport<T> is not specialized for this type T. "
                      "Please include the correct generated typesupport header for your message "
                      "(see your <module>_typesupport.inc.h or the appropriate ibmw_*_types.h).");
        return nullptr;
    }
};

template <class T>
const ibmw_type_support_base_t* GetMessageTypeSupport()
{
    return MessageTypeSupportTraits<T>::Get();
}

} // namespace ibmw

namespace ibmw::transport {

template <class T>
struct MessagePublisherTraits {
    static void PublishMsg(ibmw::transport::SenderRef publisher, ibmw::transport::ContextRef ctxRef, const T& msg)
    {
        static_assert(std::is_same_v<T, void>,
                      "Publish<T> is not specialized for this message type. "
                      "Please include the correct generated typesupport header for your message "
                      "(see your <module>_typesupport.inc.h or the appropriate ibmw_*_types.h).");
    }
};

template <class T>
void PublishMsg(ibmw::transport::SenderRef publisher, ibmw::transport::ContextRef ctxRef, const T& msg)
{
    MessagePublisherTraits<T>::PublishMsg(publisher, ctxRef, msg);
    return;
}

} // namespace ibmw::transport
