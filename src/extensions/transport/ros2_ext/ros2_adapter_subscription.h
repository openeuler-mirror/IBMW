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

#include "engine/transport/transport_driver.h"

#include "engine/transport/transport_driver_tools.h"
#include "rclcpp/subscription_base.hpp"
#include "rclcpp/subscription_options.hpp"
#include "rclcpp/version.h"

namespace ibmw::extensions::ros2_extension {

class Ros2AdapterSubscription : public rclcpp::SubscriptionBase {
public:
#if RCLCPP_VERSION_MAJOR == 16
    Ros2AdapterSubscription(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                            const rosidl_message_type_support_t& typeSupportHandle, const std::string& topicName,
                            const rcl_subscription_options_t& subscriptionOptions,
                            const runtime::core::transport::MessageHandlerWrapper& messageHandler,
                            const ibmw::runtime::core::transport::MessageHandlerTool& msgHandlerTool,
                            bool isSerialized = false)
        : rclcpp::SubscriptionBase(nodeBase, typeSupportHandle, topicName, subscriptionOptions, isSerialized),
          message_handler_(messageHandler),
          msg_handler_tool_(msgHandlerTool)
    {}
#elif RCLCPP_VERSION_MAJOR == 28
    Ros2AdapterSubscription(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                            const rosidl_message_type_support_t& typeSupportHandle, const std::string& topicName,
                            const rcl_subscription_options_t& subscriptionOptions,
                            const runtime::core::transport::MessageHandlerWrapper& messageHandler,
                            const ibmw::runtime::core::transport::MessageHandlerTool& msgHandlerTool,
                            bool isSerialized = false)
        : rclcpp::SubscriptionBase(nodeBase, typeSupportHandle, topicName, subscriptionOptions,
                                   rclcpp::SubscriptionEventCallbacks{}, isSerialized,
                                   rclcpp::DeliveredMessageKind::ROS_MESSAGE),
          message_handler_(messageHandler),
          msg_handler_tool_(msgHandlerTool)
    {}
#endif

    ~Ros2AdapterSubscription() override = default;

#if RCLCPP_VERSION_MAJOR == 28
    rclcpp::dynamic_typesupport::DynamicMessageType::SharedPtr get_shared_dynamic_message_type() override
    {
        return nullptr;
    }

    rclcpp::dynamic_typesupport::DynamicMessage::SharedPtr get_shared_dynamic_message() override { return nullptr; }

    rclcpp::dynamic_typesupport::DynamicSerializationSupport::SharedPtr get_shared_dynamic_serialization_support()
        override
    {
        return nullptr;
    }

    rclcpp::dynamic_typesupport::DynamicMessage::SharedPtr create_dynamic_message() override { return nullptr; }

    void return_dynamic_message(rclcpp::dynamic_typesupport::DynamicMessage::SharedPtr&) override {}

    void handle_dynamic_message(const rclcpp::dynamic_typesupport::DynamicMessage::SharedPtr&,
                                const rclcpp::MessageInfo&) override
    {}
#endif
    std::shared_ptr<void> create_message() override;

    std::shared_ptr<rclcpp::SerializedMessage> create_serialized_message() override;

    void handle_message(std::shared_ptr<void>& message, const rclcpp::MessageInfo& messageInfo) override;

    void handle_serialized_message(const std::shared_ptr<rclcpp::SerializedMessage>& serializedMessage,
                                   const rclcpp::MessageInfo& messageInfo) override;

    void handle_loaned_message(void* loanedMessage, const rclcpp::MessageInfo& messageInfo) override;

    void return_message(std::shared_ptr<void>& message) override;

    void return_serialized_message(std::shared_ptr<rclcpp::SerializedMessage>& message) override;

    void Start() { run_flag_.store(true); }
    void Shutdown() { run_flag_.store(false); }

private:
    std::atomic_bool run_flag_ = false;
    const runtime::core::transport::MessageHandlerWrapper& message_handler_;
    const ibmw::runtime::core::transport::MessageHandlerTool& msg_handler_tool_;
};

} // namespace ibmw::extensions::ros2_extension
