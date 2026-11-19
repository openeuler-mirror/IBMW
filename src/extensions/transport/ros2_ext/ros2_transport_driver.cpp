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

#include "ros2_ext/ros2_transport_driver.h"

#include <algorithm>
#include <regex>
#include <optional>
#include <string_view>

#include "cpp/util/string.h"
#include "cpp/util/type_support.h"
#include "ros2_ext/global.h"
#include "ros2_ext/ros2_name_encode.h"
#include "ros2_ext/detail/qos_observation.h"

#include "rcl/error_handling.h"
#include "rclcpp/version.h"
#include "rclcpp/typesupport_helpers.hpp"
#include "rmw/serialized_message.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::ros2_extension::Ros2TransportDriver::Options> {
    using Options = ibmw::extensions::ros2_extension::Ros2TransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pubTopicOptions : rhs.pub_topics_options) {
            Node pubTopicOptionsNode;
            pubTopicOptionsNode["topic"] = pubTopicOptions.topic_name;
            pubTopicOptionsNode["use_serialized"] = pubTopicOptions.use_serialized;
            pubTopicOptionsNode["qos"]["history"] = pubTopicOptions.qos.history;
            pubTopicOptionsNode["qos"]["depth"] = pubTopicOptions.qos.depth;
            pubTopicOptionsNode["qos"]["reliability"] = pubTopicOptions.qos.reliability;
            pubTopicOptionsNode["qos"]["durability"] = pubTopicOptions.qos.durability;
            pubTopicOptionsNode["qos"]["lifespan"] = pubTopicOptions.qos.lifespan;
            pubTopicOptionsNode["qos"]["deadline"] = pubTopicOptions.qos.deadline;
            pubTopicOptionsNode["qos"]["liveliness"] = pubTopicOptions.qos.liveliness;
            pubTopicOptionsNode["qos"]["liveliness_lease_duration"] = pubTopicOptions.qos.liveliness_lease_duration;
            node["publishers"].push_back(pubTopicOptionsNode);
        }

        node["subscribers"] = YAML::Node();
        for (const auto& subTopicOptions : rhs.sub_topics_options) {
            Node subTopicOptionsNode;
            subTopicOptionsNode["topic"] = subTopicOptions.topic_name;
            subTopicOptionsNode["use_serialized"] = subTopicOptions.use_serialized;
            subTopicOptionsNode["qos"]["history"] = subTopicOptions.qos.history;
            subTopicOptionsNode["qos"]["depth"] = subTopicOptions.qos.depth;
            subTopicOptionsNode["qos"]["reliability"] = subTopicOptions.qos.reliability;
            subTopicOptionsNode["qos"]["durability"] = subTopicOptions.qos.durability;
            subTopicOptionsNode["qos"]["lifespan"] = subTopicOptions.qos.lifespan;
            subTopicOptionsNode["qos"]["deadline"] = subTopicOptions.qos.deadline;
            subTopicOptionsNode["qos"]["liveliness"] = subTopicOptions.qos.liveliness;
            subTopicOptionsNode["qos"]["liveliness_lease_duration"] = subTopicOptions.qos.liveliness_lease_duration;
            node["subscribers"].push_back(subTopicOptionsNode);
        }

        return node;
    }

    static bool decodeQos(const Node& node, Options::QosOptions& qos)
    {
        if (node) {
            if (node["history"]) {
                qos.history = node["history"].as<std::string>();
            }
            if (node["depth"]) {
                qos.depth = node["depth"].as<int>();
            }
            if (node["reliability"]) {
                qos.reliability = node["reliability"].as<std::string>();
            }
            if (node["durability"]) {
                qos.durability = node["durability"].as<std::string>();
            }
            if (node["lifespan"]) {
                qos.lifespan = node["lifespan"].as<int>();
            }
            if (node["deadline"]) {
                qos.deadline = node["deadline"].as<int>();
            }
            if (node["liveliness"]) {
                qos.liveliness = node["liveliness"].as<std::string>();
            }
            if (node["liveliness_lease_duration"]) {
                qos.liveliness_lease_duration = node["liveliness_lease_duration"].as<int>();
            }
        }
        return true;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pubTopicOptionsNode : node["publishers"]) {
                auto pubTopicOptions =
                    Options::PubTopicOptions{.topic_name = pubTopicOptionsNode["topic"].as<std::string>()};
                if (pubTopicOptionsNode["qos"]) {
                    decodeQos(pubTopicOptionsNode["qos"], pubTopicOptions.qos);
                }
                if (pubTopicOptionsNode["use_serialized"]) {
                    pubTopicOptions.use_serialized = pubTopicOptionsNode["use_serialized"].as<bool>();
                }
                rhs.pub_topics_options.emplace_back(std::move(pubTopicOptions));
            }
        }

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& subTopicOptionsNode : node["subscribers"]) {
                auto subTopicOptions =
                    Options::SubTopicOptions{.topic_name = subTopicOptionsNode["topic"].as<std::string>()};
                if (subTopicOptionsNode["use_serialized"]) {
                    subTopicOptions.use_serialized = subTopicOptionsNode["use_serialized"].as<bool>();
                }
                if (subTopicOptionsNode["qos"]) {
                    decodeQos(subTopicOptionsNode["qos"], subTopicOptions.qos);
                }
                rhs.sub_topics_options.emplace_back(std::move(subTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::ros2_extension {

namespace {

constexpr std::string_view ROS2_TYPE_PREFIX = "ros2:";
constexpr int64_t NS_PER_MS = 1000000;
// A context entry is a key string followed by its value string.
constexpr size_t CONTEXT_STRINGS_PER_ENTRY = 2;

struct Ros2TypeSupportHandle {
    std::shared_ptr<rcpputils::SharedLibrary> library;
    const rosidl_message_type_support_t* handle = nullptr;
};

Ros2TypeSupportHandle LoadRos2TypeSupport(std::string_view ibmwTypeName)
{
    MW_ASSERT(ibmwTypeName.starts_with(ROS2_TYPE_PREFIX) && ibmwTypeName.size() > ROS2_TYPE_PREFIX.size(),
              "Invalid ROS2 message type '{}'.", ibmwTypeName);
    const std::string ros2TypeName(ibmwTypeName.substr(ROS2_TYPE_PREFIX.size()));
    auto library = rclcpp::get_typesupport_library(ros2TypeName, "rosidl_typesupport_cpp");
    MW_ASSERT(library != nullptr, "Cannot load ROS2 TypeSupport library for '{}'.", ros2TypeName);
    const auto* handle = rclcpp::get_typesupport_handle(ros2TypeName, "rosidl_typesupport_cpp", *library);
    MW_ASSERT(handle != nullptr, "Cannot load ROS2 TypeSupport handle for '{}'.", ros2TypeName);
    return {.library = std::move(library), .handle = handle};
}

void ApplyQosDescriptor(const runtime::core::transport::QosDescriptor& descriptor,
                        Ros2TransportDriver::Options::QosOptions& qos)
{
    const auto applyString = [&descriptor](std::string_view name, std::string& value) {
        const auto found = descriptor.policies.find(std::string(name));
        if (found != descriptor.policies.end()) {
            value = found->second;
        }
    };
    const auto applyInt32 = [&descriptor](std::string_view name, int32_t& value) {
        const auto found = descriptor.policies.find(std::string(name));
        if (found != descriptor.policies.end()) {
            value = std::stoi(found->second);
        }
    };
    const auto applyDuration = [&descriptor](std::string_view canonicalName, std::string_view legacyName,
                                             int64_t& value) {
        auto found = descriptor.policies.find(std::string(canonicalName));
        if (found == descriptor.policies.end()) {
            found = descriptor.policies.find(std::string(legacyName));
        }
        if (found != descriptor.policies.end()) {
            value = std::stoll(found->second);
        }
    };
    applyString("history", qos.history);
    applyInt32("depth", qos.depth);
    applyString("reliability", qos.reliability);
    applyString("durability", qos.durability);
    applyString("liveliness", qos.liveliness);
    applyDuration("deadline_ms", "deadline", qos.deadline);
    applyDuration("lifespan_ms", "lifespan", qos.lifespan);
    applyDuration("liveliness_lease_duration_ms", "liveliness_lease_duration", qos.liveliness_lease_duration);
}

void ApplyQosProfileDescriptor(const runtime::core::transport::QosDescriptor& descriptor, rclcpp::QoS& qos)
{
    const auto applyDuration = [&descriptor](std::string_view name, const auto& setter) {
        const auto found = descriptor.policies.find(std::string(name));
        if (found == descriptor.policies.end()) {
            return;
        }
        const int64_t nanoseconds = std::stoll(found->second);
        MW_ASSERT(nanoseconds >= 0, "ROS2 QoS duration '{}' cannot be negative.", name);
        setter(rclcpp::Duration::from_nanoseconds(nanoseconds));
    };
    applyDuration("deadline_ns", [&qos](const auto& value) { qos.deadline(value); });
    applyDuration("lifespan_ns", [&qos](const auto& value) { qos.lifespan(value); });
    applyDuration("liveliness_lease_duration_ns", [&qos](const auto& value) { qos.liveliness_lease_duration(value); });
    const auto avoid = descriptor.policies.find("avoid_ros_namespace_conventions");
    if (avoid != descriptor.policies.end()) {
        MW_ASSERT(avoid->second == "true" || avoid->second == "false" || avoid->second == "1" || avoid->second == "0",
                  "avoid_ros_namespace_conventions must be true or false.");
        qos.avoid_ros_namespace_conventions(avoid->second == "true" || avoid->second == "1");
    }
}

// The first topic options whose topic_name pattern matches the topic.
template <typename TopicOptions>
auto FindTopicOption(const std::vector<TopicOptions>& topicsOptions, const std::string& topicName)
{
    return std::find_if(topicsOptions.begin(), topicsOptions.end(), [&topicName](const TopicOptions& topicOption) {
        try {
            return std::regex_match(topicName.begin(), topicName.end(),
                                    std::regex(topicOption.topic_name, std::regex::ECMAScript));
        } catch (const std::exception& e) {
            MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", topicOption.topic_name, topicName,
                    e.what());
            return false;
        }
    });
}

// Creates the subscription that hands ROS 2 messages of a native type to the handlers.
rclcpp::SubscriptionFactory MakeSubscriptionFactory(
    const runtime::core::transport::MessageHandlerWrapper& messageHandler,
    runtime::core::transport::MessageHandlerTool* msgHandlerToolPtr, bool useSerialized,
    const rosidl_message_type_support_t* ros2TypeSupport)
{
#if RCLCPP_VERSION_MAJOR == 16
    return rclcpp::SubscriptionFactory{[&messageHandler, msgHandlerToolPtr, useSerialized, ros2TypeSupport](
                                           rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                                           const std::string& topicName,
                                           const rclcpp::QoS& qos) -> rclcpp::SubscriptionBase::SharedPtr {
        const rclcpp::SubscriptionOptionsWithAllocator<std::allocator<void>>& options =
            rclcpp::SubscriptionOptionsWithAllocator<std::allocator<void>>();

        std::shared_ptr<Ros2AdapterSubscription> subscriber = std::make_shared<Ros2AdapterSubscription>(
            nodeBase, *ros2TypeSupport, topicName, options.to_rcl_subscription_options<void>(qos), messageHandler,
            *msgHandlerToolPtr, useSerialized);
        return std::dynamic_pointer_cast<rclcpp::SubscriptionBase>(subscriber);
    }};
#elif RCLCPP_VERSION_MAJOR == 28
    return rclcpp::SubscriptionFactory{[&messageHandler, msgHandlerToolPtr, useSerialized, ros2TypeSupport](
                                           rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                                           const std::string& topicName,
                                           const rclcpp::QoS& qos) -> rclcpp::SubscriptionBase::SharedPtr {
        const rclcpp::SubscriptionOptionsWithAllocator<std::allocator<void>>& options =
            rclcpp::SubscriptionOptionsWithAllocator<std::allocator<void>>();

        std::shared_ptr<Ros2AdapterSubscription> subscriber = std::make_shared<Ros2AdapterSubscription>(
            nodeBase, *ros2TypeSupport, topicName, options.to_rcl_subscription_options(qos), messageHandler,
            *msgHandlerToolPtr, useSerialized);
        return std::dynamic_pointer_cast<rclcpp::SubscriptionBase>(subscriber);
    }};
#endif
}

// Publishes the serialized message (the last buffer of its serialization) of a native ROS 2 type.
void PublishSerializedRos2Msg(rcl_publisher_t& publisher, runtime::core::transport::MessageFrame& msgWrapper)
{
    const auto& info = msgWrapper.info;
    std::string_view serializationType = msgWrapper.ctx_ref.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }

    auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
    MW_REQUIRE(bufferArrayViewPtr,
               "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, "
               "topic_name: {}, msg_type: {}",
               serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

    const auto* bufferArrayData = bufferArrayViewPtr->Data();
    const size_t bufferArrayLen = bufferArrayViewPtr->Size();

    rcl_serialized_message_t rclSer = rmw_get_zero_initialized_serialized_message();
    rclSer.buffer = static_cast<uint8_t*>(const_cast<void*>(bufferArrayData[bufferArrayLen - 1].data));
    rclSer.buffer_length = bufferArrayData[bufferArrayLen - 1].len;
    rclSer.buffer_capacity = bufferArrayData[bufferArrayLen - 1].len;

    rcl_ret_t ret = rcl_publish_serialized_message(&publisher, &rclSer, nullptr);
    if (ret != RMW_RET_OK) {
        MW_WARN(
            "Publish serialized msg type '{}' failed in ros2 transport driver, topic '{}', module '{}', "
            "lib path '{}', error info: {}",
            info.msg_type, info.topic_name, info.module_name, info.pkg_path, rcl_get_error_string().str);
        rcl_reset_error();
    }
}

} // namespace

void Ros2TransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Ros2 transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
}

void Ros2TransportDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (auto& itr : ros2_message_handler_map_) {
        static_cast<Ros2AdapterSubscription*>(itr.second.ros_sub_handle_ptr.get())->Start();
    }
}

void Ros2TransportDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    std::vector<uint64_t> handles;
    {
        std::lock_guard lock(native_mutex_);
        for (const auto& [handle, subscriber] : native_subscribers_) {
            handles.push_back(handle);
        }
    }
    for (const auto handle : handles) {
        DetachSerializedSubscriber({handle});
    }

    for (auto& itr : ros2_send_type_wrapper_map_) {
        rcl_publisher_t& publisher = *(itr.second.publisher_ptr);
        rcl_ret_t ret = rcl_publisher_fini(
            &publisher, ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle().get());
        if (ret != RMW_RET_OK) {
            MW_WARN("Publisher fini failed in ros2 transport driver, type '{}', error info: {}", itr.first.msg_type,
                    rcl_get_error_string().str);
            rcl_reset_error();
        }
    }

    for (auto& itr : ros2_message_handler_map_) {
        static_cast<Ros2AdapterSubscription*>(itr.second.ros_sub_handle_ptr.get())->Shutdown();
    }

    ros2_node_ptr_.reset();
}

runtime::core::transport::SerializedTransportOperationsV2 Ros2TransportDriver::SerializedOperations() noexcept
{
    using namespace runtime::core::transport;
    return {.context = this,
            .supports_topic =
                [](void*, const TopicDescriptor& topic) noexcept {
                    return topic.msg_type.starts_with("ros2:") && topic.serialization_type == "ros2";
                },
            .attach_subscriber =
                [](void* driver, const SerializedSubscriberOptionsV2& options,
                   SerializedMessageCallback callback) noexcept {
                    return static_cast<Ros2TransportDriver*>(driver)->AttachSerializedSubscriber(options,
                                                                                                 std::move(callback));
                },
            .detach_subscriber =
                [](void* driver, SerializedSubscriberHandle handle) noexcept {
                    return static_cast<Ros2TransportDriver*>(driver)->DetachSerializedSubscriber(handle);
                },
            .publisher_qos =
                [](void* driver, std::string_view topic, std::string_view type) noexcept {
                    return static_cast<Ros2TransportDriver*>(driver)->EndpointQos(topic, type, true);
                },
            .subscriber_qos =
                [](void* driver, std::string_view topic, std::string_view type) noexcept {
                    return static_cast<Ros2TransportDriver*>(driver)->EndpointQos(topic, type, false);
                }};
}

void Ros2TransportDriver::FindRos2EndpointQos(const Key& key, bool publisher, std::optional<rmw_qos_profile_t>& qos,
                                              std::string& wireTopic) const
{
    if (publisher) {
        const auto it = ros2_send_type_wrapper_map_.find(key);
        if (it == ros2_send_type_wrapper_map_.end()) {
            return;
        }
        if (const auto* actual = rcl_publisher_get_actual_qos(it->second.publisher_ptr.get())) {
            qos = *actual;
        }
        if (const auto* name = rcl_publisher_get_topic_name(it->second.publisher_ptr.get())) {
            wireTopic = name;
        }
        return;
    }
    const auto it = ros2_message_handler_map_.find(key);
    if (it != ros2_message_handler_map_.end()) {
        qos = it->second.ros_sub_handle_ptr->get_actual_qos().get_rmw_qos_profile();
        wireTopic = it->second.ros_sub_handle_ptr->get_topic_name();
    }
}

void Ros2TransportDriver::FindWrappedEndpointQos(const std::string& name, bool publisher,
                                                 std::optional<rmw_qos_profile_t>& qos, std::string& wireTopic) const
{
    if (publisher) {
        const auto it = publisher_map_.find(name);
        if (it != publisher_map_.end()) {
            qos = it->second->get_actual_qos().get_rmw_qos_profile();
            wireTopic = it->second->get_topic_name();
        }
        return;
    }
    const auto it = message_handler_map_.find(name);
    if (it != message_handler_map_.end()) {
        qos = it->second.ros_sub_handle_ptr->get_actual_qos().get_rmw_qos_profile();
        wireTopic = it->second.ros_sub_handle_ptr->get_topic_name();
    }
}

ibmw::transport::QosDescriptor Ros2TransportDriver::EndpointQos(std::string_view topic, std::string_view msgType,
                                                                bool publisher) const noexcept
{
    try {
        if (!ros2_node_ptr_) {
            return {};
        }
        std::optional<rmw_qos_profile_t> qos;
        std::string wireTopic;
        if (msgType.starts_with("ros2:")) {
            FindRos2EndpointQos(Key{std::string(topic), std::string(msgType)}, publisher, qos, wireTopic);
        } else {
            FindWrappedEndpointQos(std::string(topic) + "/" + Ros2NameEncode(msgType), publisher, qos, wireTopic);
        }
        if (!qos) {
            return {};
        }
        auto result = detail::DescribeQos(*qos);
        result.policies["qos_provenance"] = "actual_entity";
        if (!wireTopic.empty()) {
            result.policies["wire_topic_name"] = wireTopic;
        }
        size_t domain = 0;
        if (rcl_node_get_domain_id(ros2_node_ptr_->get_node_base_interface()->get_rcl_node_handle(), &domain) ==
            RCL_RET_OK) {
            result.policies["domain_id"] = std::to_string(domain);
        }
        return result;
    } catch (const std::exception& error) {
        // Formatting the log line may itself throw; this function is noexcept.
        try {
            MW_ERROR("Cannot inspect ROS 2 endpoint QoS: {}", error.what());
        } catch (...) {
            // This function is noexcept; a failed log line is not reported again.
        }
    } catch (...) {
        try {
            MW_ERROR("Cannot inspect ROS 2 endpoint QoS: unknown exception");
        } catch (...) {
            // This function is noexcept; a failed log line is not reported again.
        }
    }
    return {};
}

runtime::core::transport::SerializedSubscriberHandle Ros2TransportDriver::AttachSerializedSubscriber(
    const runtime::core::transport::SerializedSubscriberOptionsV2& options,
    runtime::core::transport::SerializedMessageCallback callback) noexcept
{
    try {
        std::lock_guard lock(native_mutex_);
        MW_ASSERT(state_ == State::kInit || state_ == State::kStart, "ROS2 driver is not running.");
        MW_ASSERT(callback && !options.wire_topic_name.empty() && !options.wire_type_name.empty() &&
                      options.topic.msg_type == "ros2:" + options.wire_type_name &&
                      options.topic.serialization_type == "ros2",
                  "Invalid native ROS2 subscription.");
        Options::QosOptions settings;
        for (const auto& configured : options_.sub_topics_options) {
            if (std::regex_match(options.topic.topic, std::regex(configured.topic_name))) {
                settings = configured.qos;
                break;
            }
        }
        ApplyQosDescriptor(options.requested_qos, settings);
        auto qos = GetQos(settings);
        ApplyQosProfileDescriptor(options.requested_qos, qos);
        auto state = std::make_shared<runtime::core::transport::SerializedCallback>(std::move(callback));
        auto subscription = ros2_node_ptr_->create_generic_subscription(
            options.wire_topic_name, options.wire_type_name, qos,
            [state, topic = options.topic](std::shared_ptr<rclcpp::SerializedMessage> data) {
                try {
                    const auto& bytes = data->get_rcl_serialized_message();
                    auto payload = std::shared_ptr<ibmw::util::BufferArrayView>(
                        new ibmw::util::BufferArrayView(bytes.buffer, bytes.buffer_length),
                        [data](auto* view) { delete view; });
                    state->Invoke({.topic = topic,
                                   .receive_timestamp =
                                       static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                                 std::chrono::system_clock::now().time_since_epoch())
                                                                 .count()),
                                   .source_driver = "ros2",
                                   .payload = std::move(payload)});
                } catch (const std::exception& error) {
                    MW_ERROR_INTERVAL(1000, "Native ROS2 receive failed: {}", error.what());
                }
            });
        const uint64_t handle = next_native_handle_++;
        native_subscribers_.emplace(handle, NativeSubscriber{std::move(state), std::move(subscription)});
        return {handle};
    } catch (const std::exception& error) {
        MW_ERROR("Cannot attach native ROS2 subscriber: {}", error.what());
        return {};
    }
}

bool Ros2TransportDriver::DetachSerializedSubscriber(
    runtime::core::transport::SerializedSubscriberHandle handle) noexcept
{
    NativeSubscriber subscriber;
    {
        std::lock_guard lock(native_mutex_);
        const auto found = native_subscribers_.find(handle.value);
        if (found == native_subscribers_.end()) {
            return false;
        }
        subscriber = std::move(found->second);
        native_subscribers_.erase(found);
    }
    subscriber.callback->Stop();
    subscriber.subscription.reset();
    return true;
}

bool Ros2TransportDriver::RegisterRos2Publisher(const runtime::core::transport::TransportInfo& info,
                                                const rclcpp::QoS& qos, bool useSerialized)
{
    Key key{.topic_name = info.topic_name, .msg_type = info.msg_type};

    if (ros2_send_type_wrapper_map_.find(key) != ros2_send_type_wrapper_map_.end()) {
        return true;
    }

    auto uniquePtr = std::make_unique<rcl_publisher_t>(rcl_get_zero_initialized_publisher());

    rcl_publisher_t* publisherPtr = uniquePtr.get();
    auto typeSupport = LoadRos2TypeSupport(info.msg_type);

    std::string ros2TopicName =
        rclcpp::extend_name_with_sub_namespace(info.topic_name, ros2_node_ptr_->get_sub_namespace());

    rcl_publisher_options_t publisherOptions = rcl_publisher_get_default_options();
    publisherOptions.qos = qos.get_rmw_qos_profile();

    rcl_ret_t ret =
        rcl_publisher_init(publisherPtr, ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle().get(),
                           typeSupport.handle, ros2TopicName.c_str(), &publisherOptions);

    if (ret != RMW_RET_OK) {
        MW_WARN("Ros2 publisher init failed, type '{}', error info: {}", info.msg_type, rcl_get_error_string().str);
        rcl_reset_error();
        return false;
    }

    ros2_send_type_wrapper_map_.emplace(std::move(key),
                                        RosPubWrapper{.publisher_ptr = std::move(uniquePtr),
                                                      .use_serialized = useSerialized,
                                                      .type_support_library = std::move(typeSupport.library)});

    MW_INFO("ros2 driver register publish type for topic '{}' success.", info.topic_name);

    return true;
}

bool Ros2TransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = sendTypeWrapper.info;

        rclcpp::QoS qos(GetQos(Options::QosOptions()));

        auto findQosOption = FindTopicOption(options_.pub_topics_options, info.topic_name);

        bool useSerialized = false;
        if (findQosOption != options_.pub_topics_options.end()) {
            qos = GetQos(findQosOption->qos);
            useSerialized = findQosOption->use_serialized;
        }

        if (CheckRosMsg(info.msg_type)) {
            return RegisterRos2Publisher(info, qos, useSerialized);
        }

        std::string realRos2TopicName = info.topic_name + "/" + Ros2NameEncode(info.msg_type);

        if (publisher_map_.find(realRos2TopicName) == publisher_map_.end()) {
            publisher_map_.emplace(
                realRos2TopicName,
                ros2_node_ptr_->create_publisher<ros2_ext_proto::msg::RosMsgWrapper>(realRos2TopicName, qos));
        }

        MW_INFO("ros2 driver register publish type for topic '{}' success, real ros2 topic name is '{}'.",
                info.topic_name, realRos2TopicName);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool Ros2TransportDriver::SubscribeRos2Type(const runtime::core::transport::MessageHandlerWrapper& messageHandler,
                                            const rclcpp::QoS& qos, bool useSerialized)
{
    const auto& info = messageHandler.info;
    Key key{.topic_name = info.topic_name, .msg_type = info.msg_type};

    auto findItr = ros2_message_handler_map_.find(key);
    if (findItr != ros2_message_handler_map_.end()) {
        findItr->second.msg_handler_tool_ptr->AddMessageHandlerWrapper(&messageHandler);
        return true;
    }

    auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
    msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

    auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();
    auto typeSupport = LoadRos2TypeSupport(info.msg_type);
    const auto* ros2TypeSupport = typeSupport.handle;

    std::string ros2TopicName =
        rclcpp::extend_name_with_sub_namespace(info.topic_name, ros2_node_ptr_->get_sub_namespace());

    auto nodeTopicsInterface = rclcpp::node_interfaces::get_node_topics_interface(*ros2_node_ptr_);

    auto factory = MakeSubscriptionFactory(messageHandler, msgHandlerToolPtr, useSerialized, ros2TypeSupport);

    auto subscriber = nodeTopicsInterface->create_subscription(ros2TopicName, factory, qos);
    nodeTopicsInterface->add_subscription(subscriber, nullptr);

    ros2_message_handler_map_.emplace(key, RosSubWrapper{.msg_handler_tool_ptr = std::move(msgHandlerToolUniquePtr),
                                                         .ros_sub_handle_ptr = std::move(subscriber),
                                                         .type_support_library = std::move(typeSupport.library)});

    MW_INFO("subscribe topic '{}' success.", info.topic_name);

    return true;
}

bool Ros2TransportDriver::SubscribeWrapped(const runtime::core::transport::MessageHandlerWrapper& messageHandler,
                                           const rclcpp::QoS& qos)
{
    const auto& info = messageHandler.info;
    std::string realRos2TopicName = info.topic_name + "/" + Ros2NameEncode(info.msg_type);

    auto findItr = message_handler_map_.find(realRos2TopicName);
    if (findItr != message_handler_map_.end()) {
        findItr->second.msg_handler_tool_ptr->AddMessageHandlerWrapper(&messageHandler);
        return true;
    }

    auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
    msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

    auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();

    auto rosSubHandlePtr = ros2_node_ptr_->create_subscription<ros2_ext_proto::msg::RosMsgWrapper>(
        realRos2TopicName, qos,
        [this, topicName = info.topic_name,
         msgHandlerToolPtr](ros2_ext_proto::msg::RosMsgWrapper::UniquePtr wrapperMsg) {
            DispatchWrappedMessage(*msgHandlerToolPtr, *wrapperMsg);
        });

    message_handler_map_.emplace(realRos2TopicName,
                                 SubWrapper{.msg_handler_tool_ptr = std::move(msgHandlerToolUniquePtr),
                                            .ros_sub_handle_ptr = std::move(rosSubHandlePtr)});

    MW_INFO("subscribe topic '{}' success, real ros2 topic name is '{}'.", info.topic_name, realRos2TopicName);

    return true;
}

void Ros2TransportDriver::DispatchWrappedMessage(runtime::core::transport::MessageHandlerTool& msgHandlerTool,
                                                 const ros2_ext_proto::msg::RosMsgWrapper& wrapperMsg)
{
    try {
        auto ctxPtr = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

        const std::string& serializationType = wrapperMsg.serialization_type;
        ctxPtr->SetSerializationType(serializationType);

        size_t contextSize = wrapperMsg.context.size() / CONTEXT_STRINGS_PER_ENTRY;
        for (size_t ii = 0; ii < contextSize; ++ii) {
            const auto& key = wrapperMsg.context[ii * CONTEXT_STRINGS_PER_ENTRY];
            const auto& val = wrapperMsg.context[ii * CONTEXT_STRINGS_PER_ENTRY + 1];
            ctxPtr->SetMetaValue(key, val);
        }

        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

        if (state_.load() != State::kStart) [[unlikely]] {
            return;
        }

        msgHandlerTool.DoMessageCallback(ctxPtr, serializationType, static_cast<const void*>(wrapperMsg.data.data()),
                                         wrapperMsg.data.size());
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

bool Ros2TransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = messageHandler.info;

        Options::QosOptions requestedQos;
        bool useSerialized = false;

        auto findOption = FindTopicOption(options_.sub_topics_options, info.topic_name);

        if (findOption != options_.sub_topics_options.end()) {
            requestedQos = findOption->qos;
            useSerialized = findOption->use_serialized;
        }
        ApplyQosDescriptor(messageHandler.requested_qos, requestedQos);
        rclcpp::QoS qos(GetQos(requestedQos));
        ApplyQosProfileDescriptor(messageHandler.requested_qos, qos);

        if (CheckRosMsg(info.msg_type)) {
            return SubscribeRos2Type(messageHandler, qos, useSerialized);
        }
        return SubscribeWrapped(messageHandler, qos);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void Ros2TransportDriver::PublishRos2Msg(runtime::core::transport::MessageFrame& msgWrapper)
{
    const auto& info = msgWrapper.info;
    Key key{.topic_name = info.topic_name, .msg_type = info.msg_type};

    auto finditr = ros2_send_type_wrapper_map_.find(key);
    MW_REQUIRE(finditr != ros2_send_type_wrapper_map_.end(),
               "Publish msg type '{}' unregistered in ros2 transport driver, topic '{}', module '{}', lib path '{}'",
               info.msg_type, info.topic_name, info.module_name, info.pkg_path);

    rcl_publisher_t& publisher = *(finditr->second.publisher_ptr);
    bool useSerialized = finditr->second.use_serialized;

    if (useSerialized || (msgWrapper.msg_ptr == nullptr && !msgWrapper.serialization_cache.empty())) [[unlikely]] {
        PublishSerializedRos2Msg(publisher, msgWrapper);
        return;
    }

    ibmw::runtime::core::transport::CheckMsg(msgWrapper);
    rcl_ret_t ret = rcl_publish(&publisher, msgWrapper.msg_ptr, nullptr);
    if (ret != RMW_RET_OK) {
        MW_WARN(
            "Publish msg type '{}' failed in ros2 transport driver, topic '{}', module '{}', lib path '{}', "
            "error info: {}",
            info.msg_type, info.topic_name, info.module_name, info.pkg_path, rcl_get_error_string().str);
        rcl_reset_error();
    }
}

void Ros2TransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        const auto& info = msgWrapper.info;

        if (CheckRosMsg(info.msg_type)) {
            PublishRos2Msg(msgWrapper);
            return;
        }

        std::string realRos2TopicName = info.topic_name + "/" + Ros2NameEncode(info.msg_type);

        auto finditr = publisher_map_.find(realRos2TopicName);
        MW_REQUIRE(
            finditr != publisher_map_.end(),
            "Publish msg type '{}' unregistered in ros2 transport driver, topic '{}', module '{}', lib path '{}'",
            info.msg_type, info.topic_name, info.module_name, info.pkg_path);

        auto ros2PublisherPtr = finditr->second;

        auto publishTypeSupportRef = info.msg_type_support_ref;

        std::string_view serializationType = msgWrapper.ctx_ref.GetSerializationType();
        if (serializationType.empty()) {
            serializationType = publishTypeSupportRef.DefaultSerializationType();
        }

        auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
        MW_REQUIRE(bufferArrayViewPtr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        const auto* bufferArrayData = bufferArrayViewPtr->Data();
        const size_t bufferArrayLen = bufferArrayViewPtr->Size();
        size_t msgSize = bufferArrayViewPtr->BufferSize();

        ros2_ext_proto::msg::RosMsgWrapper wrapperMsg;
        wrapperMsg.serialization_type = serializationType;

        auto [metaKeyValsArray, metaKeyValsArrayLen] = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        wrapperMsg.context.reserve(metaKeyValsArrayLen);
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            wrapperMsg.context.emplace_back(ibmw::util::ToStdStringView(metaKeyValsArray[ii]));
        }

        wrapperMsg.data.resize(msgSize);

        auto* curPos = wrapperMsg.data.data();
        for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
            std::copy_n(static_cast<const uint8_t*>(bufferArrayData[ii].data), bufferArrayData[ii].len, curPos);
            curPos += bufferArrayData[ii].len;
        }

        ros2PublisherPtr->publish(wrapperMsg);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

rclcpp::QoS Ros2TransportDriver::GetQos(const Options::QosOptions& qosOption)
{
    rclcpp::QoS qos(qosOption.depth);

    if (qosOption.history == "keep_last") {
        qos.keep_last(qosOption.depth);
    } else if (qosOption.history == "keep_all") {
        qos.history(rclcpp::HistoryPolicy::KeepAll);
    } else {
        qos.history(rclcpp::HistoryPolicy::SystemDefault);
    }

    if (qosOption.reliability == "reliable") {
        qos.reliability(rclcpp::ReliabilityPolicy::Reliable);
    } else if (qosOption.reliability == "best_effort") {
        qos.reliability(rclcpp::ReliabilityPolicy::BestEffort);
    } else {
        qos.reliability(rclcpp::ReliabilityPolicy::SystemDefault);
    }

    if (qosOption.durability == "volatile") {
        qos.durability(rclcpp::DurabilityPolicy::Volatile);
    } else if (qosOption.durability == "transient_local") {
        qos.durability(rclcpp::DurabilityPolicy::TransientLocal);
    } else {
        qos.durability(rclcpp::DurabilityPolicy::SystemDefault);
    }

    if (qosOption.liveliness == "automatic") {
        qos.liveliness(rclcpp::LivelinessPolicy::Automatic);
    } else if (qosOption.liveliness == "manual_by_topic") {
        qos.liveliness(rclcpp::LivelinessPolicy::ManualByTopic);
    } else {
        qos.liveliness(rclcpp::LivelinessPolicy::SystemDefault);
    }

    if (qosOption.deadline != -1) {
        qos.deadline(rclcpp::Duration::from_nanoseconds(qosOption.deadline * NS_PER_MS));
    }

    if (qosOption.lifespan != -1) {
        qos.lifespan(rclcpp::Duration::from_nanoseconds(qosOption.lifespan * NS_PER_MS));
    }

    if (qosOption.liveliness_lease_duration != -1) {
        qos.liveliness_lease_duration(
            rclcpp::Duration::from_nanoseconds(qosOption.liveliness_lease_duration * NS_PER_MS));
    }
    return qos;
}

} // namespace ibmw::extensions::ros2_extension
