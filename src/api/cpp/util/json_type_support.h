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
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "c/util/type_support_base.h"
#include "cpp/util/schema_support.h"
#include "cpp/util/string.h"

namespace ibmw::json {

template <typename JsonType>
const ibmw_schema_support_base_t* GetJsonMessageSchemaSupport()
{
    static_assert(
        requires { JsonType::kJsonSchema; },
        "JSON Schema is missing. Generate this type with ibmw-gen or provide "
        "a static constexpr kJsonSchema member.");

    static const ibmw::util::SchemaSupport kSchema(
        ibmw::util::SchemaDescriptor{.type_name = "json:" + std::string(JsonType::kTypeName),
                                     .serialization_type = "json",
                                     .schema_name = JsonType::kTypeName,
                                     .schema_encoding = "jsonschema",
                                     .schema_data = JsonType::kJsonSchema,
                                     .schema_hash = {}});
    return kSchema.NativeHandle();
}

namespace json_type_support_detail {

template <typename JsonType>
bool Serialize(ibmw_string_view_t serializationType, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
               ibmw_buffer_array_t* bufferArray)
{
    std::string_view serType(serializationType.str, serializationType.len);
    if (serType != "json") {
        // Unknown serialization type
        return false;
    }
    try {
        nlohmann::json j;
        to_json(j, *static_cast<const JsonType*>(msg));
        std::string jsonStr = j.dump();

        // Allocate buffer via the framework allocator
        ibmw_buffer_t buf = allocator->allocate(allocator->ctx, bufferArray, jsonStr.size());
        if (buf.data == nullptr || buf.len < jsonStr.size()) {
            return false;
        }

        std::copy_n(jsonStr.data(), jsonStr.size(), static_cast<char*>(buf.data));

        // Update the last buffer with actual size
        if (bufferArray->len > 0) {
            bufferArray->data[bufferArray->len - 1].len = jsonStr.size();
        }

        return true;
    } catch (...) {
        return false;
    }
}

template <typename JsonType>
bool Deserialize(ibmw_string_view_t serializationType, ibmw_buffer_array_view_t bufferArrayView, void* msg)
{
    std::string_view serType(serializationType.str, serializationType.len);
    if (serType != "json") {
        // Unknown serialization type
        return false;
    }
    try {
        // Collect all buffers into a single string
        std::string jsonStr;
        for (size_t i = 0; i < bufferArrayView.len; ++i) {
            jsonStr.append(static_cast<const char*>(bufferArrayView.data[i].data), bufferArrayView.data[i].len);
        }

        if (jsonStr.empty()) {
            return false;
        }

        nlohmann::json j = nlohmann::json::parse(jsonStr);
        from_json(j, *static_cast<JsonType*>(msg));

        return true;
    } catch (...) {
        return false;
    }
}

} // namespace json_type_support_detail

/**
 * @brief Get TypeSupport for JSON-serializable structs (management extension types)
 *
 * This creates a TypeSupport that provides:
 * - JSON serialization/deserialization via nlohmann::json ADL (to_json/from_json)
 * - The "json" serialization type
 *
 * In ibmw, management extension interfaces use nlohmann::json + hand-written C++ structs
 * instead of protobuf code generation. This utility provides the type support bridge
 * between those structs and the ibmw RPC framework.
 *
 * Requirements for JsonType:
 * - Default-constructible
 * - Copy-assignable and move-assignable
 * - Has ADL to_json(json&, const JsonType&) and from_json(const json&, JsonType&)
 *   (e.g., via NLOHMANN_DEFINE_TYPE_INTRUSIVE or free functions)
 *
 * @tparam JsonType The C++ struct type with nlohmann::json serialization support
 * @tparam TypeNameTag A compile-time string tag used as the type name
 * @return Pointer to the TypeSupport structure
 */
template <typename JsonType>
const ibmw_type_support_base_t* GetJsonMessageTypeSupport()
{
    // Type name derived from the struct
    static const std::string kMsgTypeName = "json:" + std::string(JsonType::kTypeName);

    // Supported serialization types
    static const std::string kJsonType = "json";
    static const ibmw_string_view_t kSerializationTypes[] = {
        ibmw::util::ToIbmwStringView(kJsonType),
    };
    static constexpr size_t kNumSerializationTypes = sizeof(kSerializationTypes) / sizeof(kSerializationTypes[0]);

    // Static TypeSupport with JSON serialization support
    static const ibmw_type_support_base_t kTs{
        .type_name = [](void* ctx) -> ibmw_string_view_t { return ibmw::util::ToIbmwStringView(kMsgTypeName); },
        .create = [](void* ctx) -> void* { return new JsonType(); },
        .destroy = [](void* ctx, void* msg) { delete static_cast<JsonType*>(msg); },
        .copy = [](void* ctx, const void* from,
                   void* to) { *static_cast<JsonType*>(to) = *static_cast<const JsonType*>(from); },
        .move = [](void* ctx, void* from,
                   void* to) { *static_cast<JsonType*>(to) = std::move(*static_cast<JsonType*>(from)); },
        .serialize = [](void* ctx, ibmw_string_view_t serializationType, const void* msg,
                        const ibmw_buffer_array_allocator_t* allocator, ibmw_buffer_array_t* bufferArray) -> bool {
            return json_type_support_detail::Serialize<JsonType>(serializationType, msg, allocator, bufferArray);
        },
        .deserialize = [](void* ctx, ibmw_string_view_t serializationType, ibmw_buffer_array_view_t bufferArrayView,
                          void* msg) -> bool {
            return json_type_support_detail::Deserialize<JsonType>(serializationType, bufferArrayView, msg);
        },
        .serialization_types_supported_num = [](void* ctx) -> size_t { return kNumSerializationTypes; },
        .serialization_types_supported_list = [](void* ctx) -> const ibmw_string_view_t* {
            return kSerializationTypes;
        },
        .custom_type_support_ptr = [](void* ctx) -> const void* {
            return nullptr; // No custom type support for JSON types
        },
        .msg_min_size = sizeof(JsonType),
        .ctx = nullptr};

    return &kTs;
}

} // namespace ibmw::json
