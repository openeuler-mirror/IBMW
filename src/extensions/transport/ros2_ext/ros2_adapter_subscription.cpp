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

#include "ros2_ext/ros2_adapter_subscription.h"
#include "cpp/util/type_support.h"
#include "ros2_ext/global.h"

namespace ibmw::extensions::ros2_extension {
std::shared_ptr<void> Ros2AdapterSubscription::create_message()
{
    return message_handler_.info.msg_type_support_ref.CreateSharedPtr();
}

std::shared_ptr<rclcpp::SerializedMessage> Ros2AdapterSubscription::create_serialized_message()
{
    return std::make_shared<rclcpp::SerializedMessage>();
}

void Ros2AdapterSubscription::handle_message(std::shared_ptr<void>& message, const rclcpp::MessageInfo& messageInfo)
{
    if (!run_flag_.load()) {
        return;
    }

    try {
        auto ctxPtr = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP,
                             std::to_string(messageInfo.get_rmw_message_info().source_timestamp));
        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ,
                             std::to_string(messageInfo.get_rmw_message_info().publication_sequence_number));

        msg_handler_tool_.DoMessageCallback(ctxPtr, message_handler_, message);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void Ros2AdapterSubscription::handle_serialized_message(
    const std::shared_ptr<rclcpp::SerializedMessage>& serializedMessage, const rclcpp::MessageInfo& messageInfo)
{
    if (!run_flag_.load()) {
        return;
    }

    try {
        auto ctxPtr = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);
        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP,
                             std::to_string(messageInfo.get_rmw_message_info().source_timestamp));
        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ,
                             std::to_string(messageInfo.get_rmw_message_info().publication_sequence_number));

        const auto serializationType =
            std::string(message_handler_.info.msg_type_support_ref.DefaultSerializationType());
        const auto& rclSer = serializedMessage->get_rcl_serialized_message();

        msg_handler_tool_.DoMessageCallback(ctxPtr, serializationType, static_cast<const void*>(rclSer.buffer),
                                            rclSer.buffer_length);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void Ros2AdapterSubscription::handle_loaned_message(void* loanedMessage, const rclcpp::MessageInfo& messageInfo)
{
    MW_WARN("not support ros2 loaned message");
}

void Ros2AdapterSubscription::return_message(std::shared_ptr<void>& message)
{
    message.reset();
}

void Ros2AdapterSubscription::return_serialized_message(std::shared_ptr<rclcpp::SerializedMessage>& message)
{
    message.reset();
}

} // namespace ibmw::extensions::ros2_extension
