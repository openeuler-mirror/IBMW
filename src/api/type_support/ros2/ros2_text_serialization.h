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
#include <cstddef>
#include <stdexcept>
#include <string>

#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>
#include <rosidl_typesupport_introspection_cpp/message_type_support_decl.hpp>

#include "type_support/text_serialization.h"

namespace ibmw::ros2::text_detail {
using ibmw::util::text::Json;
using rosidl_typesupport_introspection_cpp::MessageMember;
using rosidl_typesupport_introspection_cpp::MessageMembers;

// Upper bound on the storage resizable arrays may claim while one message is
// read. A short JSON element such as `{}` can stand for a large nested
// message, so the input size alone does not bound the allocation.
inline constexpr size_t kMaxTextArrayBytes = size_t{256} << 20;
inline constexpr size_t MAX_MESSAGE_DEPTH = 128;

template <typename T>
const MessageMembers& Members()
{
    static const auto* members = static_cast<const MessageMembers*>(
        rosidl_typesupport_introspection_cpp::get_message_type_support_handle<T>()->data);
    return *members;
}

inline void ReadMessage(const Json& value, void* message, const MessageMembers& members, size_t depth,
                        size_t& arrayBudget);
inline Json WriteMessage(const void* message, const MessageMembers& members, size_t depth = 0);

// Calls callback with a null pointer of the C++ type of an integer ROS 2 field; false for other types.
template <typename Callback>
bool IntegerScalar(uint8_t type, Callback& callback)
{
    using namespace rosidl_typesupport_introspection_cpp; // ROS_TYPE_* constants
    switch (type) {
        case ROS_TYPE_CHAR:
        case ROS_TYPE_OCTET:
        case ROS_TYPE_UINT8:
            callback(static_cast<uint8_t*>(nullptr));
            break;
        case ROS_TYPE_INT8:
            callback(static_cast<int8_t*>(nullptr));
            break;
        case ROS_TYPE_UINT16:
            callback(static_cast<uint16_t*>(nullptr));
            break;
        case ROS_TYPE_INT16:
            callback(static_cast<int16_t*>(nullptr));
            break;
        case ROS_TYPE_UINT32:
            callback(static_cast<uint32_t*>(nullptr));
            break;
        case ROS_TYPE_INT32:
            callback(static_cast<int32_t*>(nullptr));
            break;
        case ROS_TYPE_UINT64:
            callback(static_cast<uint64_t*>(nullptr));
            break;
        case ROS_TYPE_INT64:
            callback(static_cast<int64_t*>(nullptr));
            break;
        default:
            return false;
    }
    return true;
}

// Same for floating point, character, boolean and string fields.
template <typename Callback>
bool OtherScalar(uint8_t type, Callback& callback)
{
    using namespace rosidl_typesupport_introspection_cpp; // ROS_TYPE_* constants
    switch (type) {
        case ROS_TYPE_FLOAT:
            callback(static_cast<float*>(nullptr));
            break;
        case ROS_TYPE_DOUBLE:
            callback(static_cast<double*>(nullptr));
            break;
        case ROS_TYPE_LONG_DOUBLE:
            callback(static_cast<long double*>(nullptr));
            break;
        case ROS_TYPE_WCHAR:
            callback(static_cast<char16_t*>(nullptr));
            break;
        case ROS_TYPE_BOOLEAN:
            callback(static_cast<bool*>(nullptr));
            break;
        case ROS_TYPE_STRING:
            callback(static_cast<std::string*>(nullptr));
            break;
        default:
            return false;
    }
    return true;
}

template <typename Callback>
void Scalar(uint8_t type, Callback&& callback)
{
    if (!OtherScalar(type, callback) && !IntegerScalar(type, callback)) {
        throw std::invalid_argument("Unsupported ROS 2 text field type.");
    }
}

inline size_t ElementSize(const MessageMember& f)
{
    if (f.type_id_ == rosidl_typesupport_introspection_cpp::ROS_TYPE_MESSAGE) {
        return static_cast<const MessageMembers*>(f.members_->data)->size_of_;
    }
    size_t size = 0;
    Scalar(f.type_id_, [&size](auto* tag) { size = sizeof(*tag); });
    return size;
}

inline const MessageMember& FindMember(const MessageMembers& members, const std::string& name)
{
    for (uint32_t i = 0; i < members.member_count_; ++i) {
        if (name == members.members_[i].name_) {
            return members.members_[i];
        }
    }
    throw std::invalid_argument("Unknown message field: " + name);
}

// Checks the JSON array against the field bounds, resizes a resizable array and returns the element count.
inline size_t PrepareArrayField(const MessageMember& f, const Json& input, void* storage, const std::string& name,
                                size_t& arrayBudget)
{
    if (!input.is_array()) {
        throw std::invalid_argument("Expected an array: " + name);
    }
    const size_t count = input.size();
    if (f.array_size_ && (f.is_upper_bound_ ? count > f.array_size_ : count != f.array_size_)) {
        throw std::invalid_argument("Invalid array length: " + name);
    }
    if (f.array_size_ && !f.is_upper_bound_) {
        return count;
    }
    if (!f.resize_function) {
        throw std::invalid_argument("Array cannot be resized: " + name);
    }
    const size_t elementSize = std::max<size_t>(ElementSize(f), 1);
    if (count > arrayBudget / elementSize) {
        throw std::length_error("Arrays exceed the decoded size limit: " + name);
    }
    arrayBudget -= count * elementSize;
    f.resize_function(storage, count);
    return count;
}

inline void ReadScalarElement(const MessageMember& f, const Json& item, void* storage, size_t index,
                              const std::string& name)
{
    Scalar(f.type_id_, [&item, &f, &name, &storage, &index](auto* tag) {
        using T = std::remove_pointer_t<decltype(tag)>;
        T converted{};
        ibmw::util::text::Read(item, converted);
        if constexpr (std::is_same_v<T, std::string>) {
            if (f.string_upper_bound_ && converted.size() > f.string_upper_bound_) {
                throw std::out_of_range("String exceeds its bound: " + name);
            }
        }
        if (!f.is_array_) {
            *static_cast<T*>(storage) = std::move(converted);
        } else if (f.assign_function) {
            f.assign_function(storage, index, &converted);
        } else {
            *static_cast<T*>(f.get_function(storage, index)) = std::move(converted);
        }
    });
}

inline void ReadMessage(const Json& value, void* message, const MessageMembers& members, size_t depth,
                        size_t& arrayBudget)
{
    using rosidl_typesupport_introspection_cpp::ROS_TYPE_MESSAGE;
    if (depth > MAX_MESSAGE_DEPTH || !value.is_object()) {
        throw std::invalid_argument("Expected a message object (maximum depth " + std::to_string(MAX_MESSAGE_DEPTH) +
                                    ").");
    }
    for (auto it = value.begin(); it != value.end(); ++it) {
        const auto& f = FindMember(members, it.key());
        void* storage = static_cast<char*>(message) + f.offset_;
        const auto& input = it.value();
        const size_t count = f.is_array_ ? PrepareArrayField(f, input, storage, it.key(), arrayBudget) : 1;
        for (size_t index = 0; index < count; ++index) {
            const auto& item = f.is_array_ ? input[index] : input;
            if (f.type_id_ == ROS_TYPE_MESSAGE) {
                void* nested = f.is_array_ ? f.get_function(storage, index) : storage;
                ReadMessage(item, nested, *static_cast<const MessageMembers*>(f.members_->data), depth + 1,
                            arrayBudget);
            } else {
                ReadScalarElement(f, item, storage, index, it.key());
            }
        }
    }
}

inline void ReadMessage(const Json& value, void* message, const MessageMembers& members)
{
    size_t arrayBudget = kMaxTextArrayBytes;
    ReadMessage(value, message, members, 0, arrayBudget);
}

inline Json WriteElement(const MessageMember& f, const void* storage, size_t index, size_t depth)
{
    using rosidl_typesupport_introspection_cpp::ROS_TYPE_MESSAGE;
    if (f.type_id_ == ROS_TYPE_MESSAGE) {
        const void* nested = f.is_array_ ? f.get_const_function(storage, index) : storage;
        return WriteMessage(nested, *static_cast<const MessageMembers*>(f.members_->data), depth + 1);
    }
    Json item;
    Scalar(f.type_id_, [&f, &storage, &index, &item](auto* tag) {
        using T = std::remove_pointer_t<decltype(tag)>;
        T value{};
        if (!f.is_array_) {
            value = *static_cast<const T*>(storage);
        } else if (f.fetch_function) {
            f.fetch_function(storage, index, &value);
        } else {
            value = *static_cast<const T*>(f.get_const_function(storage, index));
        }
        item = ibmw::util::text::Write(value);
    });
    return item;
}

inline Json WriteMessage(const void* message, const MessageMembers& members, size_t depth)
{
    if (depth > MAX_MESSAGE_DEPTH) {
        throw std::invalid_argument("Message nesting exceeds " + std::to_string(MAX_MESSAGE_DEPTH) + ".");
    }
    auto result = Json::object();
    for (uint32_t i = 0; i < members.member_count_; ++i) {
        const auto& f = members.members_[i];
        const void* storage = static_cast<const char*>(message) + f.offset_;
        const size_t count = f.is_array_ ? f.size_function(storage) : 1;
        Json field = f.is_array_ ? Json::array() : Json{};
        for (size_t index = 0; index < count; ++index) {
            Json item = WriteElement(f, storage, index, depth);
            if (f.is_array_) {
                field.push_back(std::move(item));
            } else {
                field = std::move(item);
            }
        }
        result[f.name_] = std::move(field);
    }
    return result;
}
} // namespace ibmw::ros2::text_detail
