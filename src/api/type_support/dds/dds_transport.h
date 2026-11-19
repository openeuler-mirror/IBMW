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

// Public DDS TypeSupport adapter used by generated modules. It depends on the
// framework-owned TypeSupport API, not on the DDS transport extension.

#pragma once

#include <concepts>
#include <functional>
#include <memory>
#include <string>

#include "cpp/transport/loaned_sample.h"
#include "cpp/transport/transport_handle.h"
#include "type_support/dds/dds_type_support.h"

namespace ibmw::transport {

/**
 * @brief Register native DDS message type for publishing
 *
 * @tparam DdsType The DDS message type
 * @param publisher The publisher reference
 * @param typeName Optional explicit DDS type name. If empty, uses DdsTypeName<DdsType>.
 * @return true if registration succeeded
 */
template <typename DdsType>
inline bool RegisterSendType(SenderRef publisher, const std::string& typeName = "")
{
    return publisher.RegisterSendType(ibmw::dds::GetDdsMessageTypeSupport<DdsType>(typeName));
}

/**
 * @brief Publish a native DDS message with context
 *
 * @tparam DdsType The DDS message type
 * @param publisher The publisher reference
 * @param ctxRef The context reference
 * @param msg The DDS message to publish
 * @param typeName Optional explicit DDS type name. If empty, uses DdsTypeName<DdsType>.
 */
template <typename DdsType>
inline void Send(SenderRef publisher, ContextRef ctxRef, const DdsType& msg, const std::string& typeName = "")
{
    static const std::string kMsgTypeName = [&typeName]() {
        std::string name = typeName.empty() ? ibmw::dds::DdsTypeName<DdsType>::get() : typeName;
        return "dds:" + name;
    }();

    if (ctxRef) {
        ctxRef.SetSerializationType("cdr");
        publisher.Send(kMsgTypeName, ctxRef, static_cast<const void*>(&msg));
        return;
    }

    publisher.Send(kMsgTypeName, ContextRef(), static_cast<const void*>(&msg));
}

/**
 * @brief Publish a native DDS message without context
 *
 * @tparam DdsType The DDS message type
 * @param publisher The publisher reference
 * @param msg The DDS message to publish
 * @param typeName Optional explicit DDS type name. If empty, uses DdsTypeName<DdsType>.
 */
template <typename DdsType>
inline void Send(SenderRef publisher, const DdsType& msg, const std::string& typeName = "")
{
    Send<DdsType>(publisher, ContextRef(), msg, typeName);
}

/**
 * @brief Subscribe to native DDS messages with context
 *
 * @tparam DdsType The DDS message type
 * @param subscriber The subscriber reference
 * @param callback The callback function receiving context and message
 * @param typeName Optional explicit DDS type name. If empty, uses DdsTypeName<DdsType>.
 * @return true if subscription succeeded
 */
template <typename DdsType>
inline bool OnMessage(ReceiverRef subscriber,
                      std::function<void(ContextRef, const std::shared_ptr<const DdsType>&)>&& callback,
                      const std::string& typeName = "")
{
    return subscriber.OnMessage(
        ibmw::dds::GetDdsMessageTypeSupport<DdsType>(typeName),
        [callback{std::move(callback)}](const ibmw_transport_context_base_t* ctxPtr, const void* msgPtr,
                                        ibmw_function_base_t* releaseCallbackBase) {
            SubscriberReleaseCallback releaseCallback(releaseCallbackBase);
            callback(ContextRef(ctxPtr), std::shared_ptr<const DdsType>(static_cast<const DdsType*>(msgPtr),
                                                                        [releaseCallback{std::move(releaseCallback)}](
                                                                            const DdsType*) { releaseCallback(); }));
        });
}

/**
 * @brief Subscribe to native DDS messages without context
 *
 * @tparam DdsType The DDS message type
 * @param subscriber The subscriber reference
 * @param callback The callback function receiving only the message
 * @param typeName Optional explicit DDS type name. If empty, uses DdsTypeName<DdsType>.
 * @return true if subscription succeeded
 */
template <typename DdsType>
inline bool OnMessage(ReceiverRef subscriber, std::function<void(const std::shared_ptr<const DdsType>&)>&& callback,
                      const std::string& typeName = "")
{
    return subscriber.OnMessage(
        ibmw::dds::GetDdsMessageTypeSupport<DdsType>(typeName),
        [callback{std::move(callback)}](const ibmw_transport_context_base_t* ctxPtr, const void* msgPtr,
                                        ibmw_function_base_t* releaseCallbackBase) {
            SubscriberReleaseCallback releaseCallback(releaseCallbackBase);
            callback(std::shared_ptr<const DdsType>(
                static_cast<const DdsType*>(msgPtr),
                [releaseCallback{std::move(releaseCallback)}](const DdsType*) { releaseCallback(); }));
        });
}

} // namespace ibmw::transport

namespace ibmw::dds {

/**
 * @brief Concept satisfied by any DDS type that has a DdsTypeName specialization
 *        AND supports FastCDR serialization (i.e., eprosima::fastcdr::serialize).
 *
 * In practice, all types registered with IBMW_DDS_TYPE_NAME() and generated
 * by fastddsgen satisfy this concept.
 */
template <typename T>
concept DdsMessage = requires {
    { ibmw::dds::DdsTypeName<T>::get() } -> std::convertible_to<std::string>;
};

} // namespace ibmw::dds

namespace ibmw::transport {

template <ibmw::dds::DdsMessage MsgType>
class SenderAccess<MsgType> : public SenderAccessBase {
public:
    explicit SenderAccess(SenderRef publisher)
        : SenderAccessBase(publisher, std::string("dds:") + ibmw::dds::DdsTypeName<MsgType>::get())
    {}
    ~SenderAccess() = default;

    static bool RegisterSendType(SenderRef publisher) { return ibmw::transport::RegisterSendType<MsgType>(publisher); }

    bool RegisterSendType() { return publisher_.RegisterSendType(ibmw::dds::GetDdsMessageTypeSupport<MsgType>()); }

    void Send(const MsgType& msg) { Send(ContextRef(), msg); }

    void Send(ContextRef ctxRef, const MsgType& msg)
    {
        if (ctxRef) {
            if (ctxRef.GetSerializationType().empty()) {
                ctxRef.SetSerializationType("cdr");
            }
            SendImpl(ctxRef, static_cast<const void*>(&msg));
            return;
        }

        auto ctxPtr = NewContextSharedPtr();
        ctxPtr->SetSerializationType("cdr");
        SendImpl(*ctxPtr, static_cast<const void*>(&msg));
    }

    LoanedSample<MsgType> Loan(LoanMode mode = kLoanModePodOnly)
    {
        auto handle = LoanImpl(sizeof(MsgType), mode);
        if (handle.user_payload_ptr == nullptr) {
            return {};
        }
        return LoanedSample<MsgType>(GetSenderRef(), handle);
    }

    LoanedSample<MsgType> BorrowBytes(size_t bytes, LoanMode mode = kLoanModePodOnly)
    {
        if (bytes < sizeof(MsgType)) {
            return {};
        }
        auto handle = LoanImpl(bytes, mode);
        if (handle.user_payload_ptr == nullptr) {
            return {};
        }
        return LoanedSample<MsgType>(GetSenderRef(), handle);
    }

    bool Publish(LoanedSample<MsgType>&& sample)
    {
        if (!sample.is_valid()) {
            return false;
        }
        auto handle = sample.ExtractForPublish();
        PublishLoanedImpl(handle);
        return true;
    }
};

template <ibmw::dds::DdsMessage MsgType>
class ReceiverAccess<MsgType> : public ReceiverAccessBase {
public:
    explicit ReceiverAccess(ReceiverRef subscriber)
        : ReceiverAccessBase(subscriber, std::string("dds:") + ibmw::dds::DdsTypeName<MsgType>::get())
    {}
    ~ReceiverAccess() = default;

    bool OnMessage(std::function<void(ContextRef, const std::shared_ptr<const MsgType>&)>&& callback)
    {
        return ibmw::transport::OnMessage<MsgType>(subscriber_, std::move(callback));
    }

    bool OnMessage(std::function<void(const std::shared_ptr<const MsgType>&)>&& callback)
    {
        return ibmw::transport::OnMessage<MsgType>(subscriber_, std::move(callback));
    }
};

} // namespace ibmw::transport
