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

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <fastdds/dds/topic/TopicDataType.hpp>

// Fix conflict: ROS Humble's FastRTPS TypesBase.h defines MEMBER_ID_INVALID as
// a macro (#define MEMBER_ID_INVALID 0X0FFFFFFF), which clashes with FastCDR v2's
// MemberId.hpp that uses it as a static const variable name. Undefine before
// FastCDR v2 headers are pulled in via ros2_type_support.h -> ros2_cdr_serializer.h.
#ifdef MEMBER_ID_INVALID
#undef MEMBER_ID_INVALID
#endif

#include "ros2_type_support.h"
#include "ibmw_ros2_type_support.h"
#include "ros2_text_serialization.h"

namespace ibmw::ros2 {

/**
 * @brief ROS2 TypeSupport factory
 *
 * Manages creation of TypeSupport for all registered ROS2 message types.
 */
class ROS2TypeSupportFactory {
public:
    using TypeSupportCreator = std::function<std::shared_ptr<eprosima::fastdds::dds::TopicDataType>()>;

    static ROS2TypeSupportFactory& Instance()
    {
        static ROS2TypeSupportFactory instance;
        return instance;
    }

    /**
     * @brief Register a TypeSupport creator
     *
     * @param ros2TypeName ROS2 type name (e.g., "std_msgs/msg/String")
     * @param creator TypeSupport creation function
     */
    void RegisterType(const std::string& ros2TypeName, TypeSupportCreator creator)
    {
        type_creators_[ros2TypeName] = std::move(creator);
    }

    /**
     * @brief Create a TypeSupport instance
     *
     * @param ros2TypeName ROS2 type name
     * @return TypeSupport shared_ptr, nullptr on failure
     */
    std::shared_ptr<eprosima::fastdds::dds::TopicDataType> CreateTypeSupport(const std::string& ros2TypeName) const
    {
        auto it = type_creators_.find(ros2TypeName);
        if (it == type_creators_.end()) {
            return nullptr;
        }
        return it->second();
    }

    /**
     * @brief Check if a type is registered
     */
    bool HasType(const std::string& ros2TypeName) const
    {
        return type_creators_.find(ros2TypeName) != type_creators_.end();
    }

    /**
     * @brief Get all registered type names
     */
    std::vector<std::string> GetRegisteredTypes() const
    {
        std::vector<std::string> types;
        types.reserve(type_creators_.size());
        for (const auto& [name, _] : type_creators_) {
            types.push_back(name);
        }
        return types;
    }

private:
    ROS2TypeSupportFactory() = default;

    std::unordered_map<std::string, TypeSupportCreator> type_creators_;
};

/**
 * @brief Auto-registration helper for TypeSupport
 *
 * Usage:
 *   static TypeSupportRegistrar<std_msgs::msg::String> registrar(
 *     "std_msgs/msg/String",
 *     "std_msgs::msg::dds_::String_",
 *     false);
 */
template <typename ROS2MsgType>
class TypeSupportRegistrar {
public:
    TypeSupportRegistrar(const std::string& ros2TypeName, const std::string& ddsTypeName, bool isPlain)
    {
        static_cast<void>(isPlain);
        ROS2TypeSupportFactory::Instance().RegisterType(ros2TypeName, [ddsTypeName]() {
            return std::make_shared<ROS2TypeSupport<ROS2MsgType>>(ddsTypeName, false);
        });
    }
};

} // namespace ibmw::ros2

// ========================================================================
// Implementation of GetIbmwTypeSupport — constructs ibmw_type_support_base_t
// directly from the template parameter + the given ros2_type_name.
// This does NOT use ROS2TypeSupportFactory (which is for extension-level
// dynamic type support only).  Instead it creates ROS2TypeSupport<T>
// directly.
// ========================================================================

namespace ibmw::ros2 {

namespace detail_impl {

inline constexpr char kRos2SerializationType[] = "ros2";
inline constexpr ibmw_string_view_t kRos2SerializationTypes[] = {
    {.str = kRos2SerializationType, .len = sizeof(kRos2SerializationType) - 1}, {.str = "json", .len = 4}};

inline bool IsRos2SerializationType(ibmw_string_view_t serializationType) noexcept
{
    return serializationType.str != nullptr &&
           std::string_view(serializationType.str, serializationType.len) == kRos2SerializationType;
}

template <typename ROS2MsgType>
bool SerializeRos2Message(ibmw_string_view_t serializationType, const void* message,
                          const ibmw_buffer_array_allocator_t* allocator, ibmw_buffer_array_t* bufferArray) noexcept
{
    if (serializationType.str == nullptr || message == nullptr || allocator == nullptr ||
        allocator->allocate == nullptr || bufferArray == nullptr) {
        return false;
    }

    try {
        if (util::ToStdStringView(serializationType) == "json") {
            return util::text::Store(text_detail::WriteMessage(message, text_detail::Members<ROS2MsgType>()), allocator,
                                     bufferArray);
        }
        if (!IsRos2SerializationType(serializationType)) {
            return false;
        }
        rtps_compat::SerializedPayload_t payload;
        if (!ROS2CdrSerializer::Serialize(*static_cast<const ROS2MsgType*>(message), &payload)) {
            return false;
        }
        const auto serializedSize = static_cast<size_t>(payload.length);
        if (payload.data == nullptr || serializedSize == 0) {
            return false;
        }
        auto buffer = allocator->allocate(allocator->ctx, bufferArray, serializedSize);
        if (buffer.data == nullptr || buffer.len < serializedSize || bufferArray->data == nullptr ||
            bufferArray->len == 0) {
            return false;
        }
        std::copy_n(payload.data, serializedSize, static_cast<unsigned char*>(buffer.data));
        bufferArray->data[bufferArray->len - 1].len = serializedSize;
        return true;
    } catch (...) {
        return false;
    }
}

template <typename ROS2MsgType>
bool DeserializeRos2Message(ibmw_string_view_t serializationType, ibmw_buffer_array_view_t buffers,
                            void* message) noexcept
{
    if (serializationType.str == nullptr || message == nullptr || buffers.data == nullptr || buffers.len == 0) {
        return false;
    }

    try {
        if (util::ToStdStringView(serializationType) == "json") {
            text_detail::ReadMessage(util::text::Parse(buffers), message, text_detail::Members<ROS2MsgType>());
            return true;
        }
        if (!IsRos2SerializationType(serializationType)) {
            return false;
        }
        size_t serializedSize = 0;
        for (size_t index = 0; index < buffers.len; ++index) {
            if (buffers.data[index].data == nullptr || serializedSize > std::numeric_limits<uint32_t>::max() ||
                buffers.data[index].len > std::numeric_limits<uint32_t>::max() - serializedSize) {
                return false;
            }
            serializedSize += buffers.data[index].len;
        }
        if (serializedSize == 0 || serializedSize > std::numeric_limits<uint32_t>::max()) {
            return false;
        }

        rtps_compat::SerializedPayload_t payload;
        payload.reserve(static_cast<uint32_t>(serializedSize));
        if (payload.data == nullptr || payload.max_size < serializedSize) {
            return false;
        }
        auto* destination = payload.data;
        for (size_t index = 0; index < buffers.len; ++index) {
            std::copy_n(static_cast<const unsigned char*>(buffers.data[index].data), buffers.data[index].len,
                        destination);
            destination += buffers.data[index].len;
        }
        payload.length = static_cast<uint32_t>(serializedSize);
        return ROS2CdrSerializer::Deserialize(&payload, *static_cast<ROS2MsgType*>(message));
    } catch (...) {
        return false;
    }
}

// Convert a ROS2 type name like "example_ros2/msg/RosTestMsg" into the
// DDS type name convention: "example_ros2::msg::dds_::RosTestMsg_".
inline std::string Ros2TypeNameToDdsTypeName(const std::string& ros2Name)
{
    auto lastSlash = ros2Name.rfind('/');
    if (lastSlash == std::string::npos) {
        return ros2Name;
    }
    std::string prefix = ros2Name.substr(0, lastSlash);
    std::string typeName = ros2Name.substr(lastSlash + 1);
    std::string ddsPrefix;
    for (char c : prefix) {
        if (c == '/') {
            ddsPrefix += "::";
        } else {
            ddsPrefix += c;
        }
    }
    return ddsPrefix + "::dds_::" + typeName + "_";
}

} // namespace detail_impl

template <typename ROS2MsgType>
const ibmw_type_support_base_t* GetIbmwTypeSupport(const std::string& ros2TypeName)
{
    // Derive the DDS type name
    static const std::string kDdsTypeName = detail_impl::Ros2TypeNameToDdsTypeName(ros2TypeName);

    // Wrap as eprosima::fastdds::dds::TypeSupport. TypeSupport owns the
    // TopicDataType pointer, so do not keep a second shared_ptr owner here.
    // Keep the ROS2-compatible DDS lane on the typed-object path even for
    // fixed-size/trivially-copyable ROS2 messages such as std_msgs/msg/Bool and
    // std_msgs/msg/Int32.  Marking this handwritten TopicDataType as FastDDS
    // plain lets FastDDS engage its PlainCdr optimizations, but this type support
    // does not provide the full generated ROSIDL plain-type metadata/layout
    // contract.  The result is that stock ROS2 -> IBMW samples can be discovered
    // but never delivered to the user callback.  Native DDS types still keep
    // their dedicated plain fast path through dds_types::PlainDdsPubSubType.
    static eprosima::fastdds::dds::TypeSupport typeSupport(
        new ibmw::ros2::ROS2TypeSupport<ROS2MsgType>(kDdsTypeName, false));

    // ibmw type name: ros2:std_msgs/msg/String
    static const std::string kIbmwTypeName = "ros2:" + ros2TypeName;

    // Create ibmw TypeSupport
    static const ibmw_type_support_base_t kTs{
        .type_name = [](void*) -> ibmw_string_view_t { return ibmw::util::ToIbmwStringView(kIbmwTypeName); },

        .create = [](void*) -> void* { return new ROS2MsgType(); },

        .destroy = [](void*, void* msg) { delete static_cast<ROS2MsgType*>(msg); },

        .copy = [](void*, const void* from,
                   void* to) { *static_cast<ROS2MsgType*>(to) = *static_cast<const ROS2MsgType*>(from); },

        .move = [](void*, void* from,
                   void* to) { *static_cast<ROS2MsgType*>(to) = std::move(*static_cast<ROS2MsgType*>(from)); },

        .serialize = [](void*, ibmw_string_view_t serializationType, const void* message,
                        const ibmw_buffer_array_allocator_t* allocator, ibmw_buffer_array_t* bufferArray) -> bool {
            return detail_impl::SerializeRos2Message<ROS2MsgType>(serializationType, message, allocator, bufferArray);
        },

        .deserialize = [](void*, ibmw_string_view_t serializationType, ibmw_buffer_array_view_t buffers, void* message)
            -> bool { return detail_impl::DeserializeRos2Message<ROS2MsgType>(serializationType, buffers, message); },

        .serialization_types_supported_num = [](void*) -> size_t { return 2; },

        .serialization_types_supported_list = [](void*) -> const ibmw_string_view_t* {
            return detail_impl::kRos2SerializationTypes;
        },

        // Return FastDDS TypeSupport for DDS driver
        .custom_type_support_ptr = [](void*) -> const void* { return &typeSupport; },

        .msg_min_size = sizeof(ROS2MsgType),
        .ctx = nullptr};

    return &kTs;
}

} // namespace ibmw::ros2

// Message traits supply the canonical name to the shared TypeSupport factory.
#include <rosidl_runtime_cpp/traits.hpp>

namespace ibmw {
template <typename ROS2MsgType>
const ibmw_type_support_base_t* GetRos2MessageTypeSupport()
{
    return ros2::GetIbmwTypeSupport<ROS2MsgType>(rosidl_generator_traits::name<ROS2MsgType>());
}
} // namespace ibmw
