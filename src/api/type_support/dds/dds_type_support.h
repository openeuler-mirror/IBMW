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

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>

// v2-to-v1 compat: provides CdrSizeCalculator, CdrVersion, MemberId, etc.
#include "type_support/dds/fastcdr_v1_compat.h"

#include <fastdds/dds/topic/TypeSupport.hpp>

#include "c/util/type_support_base.h"
#include "cpp/util/schema_support.h"
#include "cpp/util/string.h"
#include "type_support/dds/generic_dds_pubsub_type.h"
#include "type_support/dds/plain_dds_pubsub_type.h"
#include "type_support/text_serialization.h"

namespace ibmw::dds {

/**
 * @brief Trait to extract the DDS type name from a DDS message type.
 *
 * Users should specialize this for their DDS types. By default, fastddsgen
 * generates a static constexpr member or we can use the IDL-qualified name.
 *
 * The default implementation returns the RTTI name (which is not ideal).
 * Prefer providing explicit specializations via IBMW_DDS_TYPE_NAME macro.
 */
template <typename DdsType>
struct DdsTypeName {
    static std::string get()
    {
        // Default: use the type's static type_name if available via ADL,
        // otherwise fall back to a placeholder.
        return typeid(DdsType).name();
    }
};

/**
 * @brief Create Schema Support for a native DDS type from its canonical IDL.
 *
 * The IDL string is normally provided by the generated *Schema.hpp header
 * emitted by DdsIdlGenCode.cmake. Dependencies must be concatenated by the
 * package before calling this function.
 */
template <typename DdsType>
const ibmw_schema_support_base_t* GetDdsMessageSchemaSupport(std::string_view schemaName, std::string_view canonicalIdl,
                                                             const std::string& typeName = "")
{
    static const ibmw::util::SchemaSupport kSchema(
        ibmw::util::SchemaDescriptor{.type_name = "dds:" + (typeName.empty() ? DdsTypeName<DdsType>::get() : typeName),
                                     .serialization_type = "cdr",
                                     .schema_name = std::string(schemaName),
                                     .schema_encoding = "omgidl",
                                     .schema_data = std::string(canonicalIdl),
                                     .schema_hash = {}});
    return kSchema.NativeHandle();
}

/**
 * @brief Macro to register a DDS type name for use with GetDdsMessageTypeSupport.
 *
 * Usage:
 *   IBMW_DDS_TYPE_NAME(ibmw::protocols::example::GetFooDataReq,
 *                       "ibmw::protocols::example::GetFooDataReq")
 */
#define IBMW_DDS_TYPE_NAME(DdsType, TypeName) \
    namespace ibmw::dds {                     \
    template <>                               \
    struct DdsTypeName<DdsType> {             \
        static std::string get()              \
        {                                     \
            return TypeName;                  \
        }                                     \
    };                                        \
    }

namespace dds_type_support_detail {

inline constexpr size_t CDR_ENCAPSULATION_SIZE = 4;
inline constexpr std::string_view DDS_TYPE_PREFIX = "dds:";

#if defined(FASTCDR_VERSION_MAJOR) && FASTCDR_VERSION_MAJOR >= 2
inline constexpr auto DDS_CDR_TYPE = eprosima::fastcdr::DDS_CDR;
#else
inline constexpr auto DDS_CDR_TYPE = eprosima::fastcdr::Cdr::DDS_CDR;
#endif

template <typename DdsType>
bool SerializeCdr(const DdsType& data, const ibmw_buffer_array_allocator_t* allocator, ibmw_buffer_array_t* bufferArray)
{
    // Estimate serialized size using compat CdrSizeCalculator
    eprosima::fastcdr::CdrSizeCalculator calculator(eprosima::fastcdr::CdrVersion::XCDRv2);
    size_t currentAlignment = 0;
    size_t estimatedSize = calculator.calculate_serialized_size(data, currentAlignment);
    // Add encapsulation header (4 bytes)
    estimatedSize += CDR_ENCAPSULATION_SIZE;

    // Allocate buffer via the framework allocator
    ibmw_buffer_t buf = allocator->allocate(allocator->ctx, bufferArray, estimatedSize);
    if (buf.data == nullptr || buf.len < estimatedSize) {
        return false;
    }

    // Serialize using FastCDR v1
    try {
        eprosima::fastcdr::FastBuffer fastBuffer(static_cast<char*>(buf.data), buf.len);
        eprosima::fastcdr::Cdr cdr(fastBuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, DDS_CDR_TYPE);
        cdr.serialize_encapsulation();
        // Use free-function serialize (not operator<< which requires
        // member serialize() in v1)
        eprosima::fastcdr::serialize(cdr, data);

        // Update the buffer with actual serialized size
        size_t actualSize = ibmw::fastcdr_compat::get_serialized_data_length(cdr);
        if (bufferArray->len > 0) {
            bufferArray->data[bufferArray->len - 1].len = actualSize;
        }
    } catch (...) {
        return false;
    }

    return true;
}

template <typename DdsType>
bool Serialize(ibmw_string_view_t serializationType, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
               ibmw_buffer_array_t* bufferArray)
{
    std::string_view serType(serializationType.str, serializationType.len);

    if (serType == "json") {
        try {
            return util::text::Store(util::text::Write(*static_cast<const DdsType*>(msg)), allocator, bufferArray);
        } catch (...) {
            return false;
        }
    }

    if (serType == "cdr") {
        return SerializeCdr(*static_cast<const DdsType*>(msg), allocator, bufferArray);
    }

    // Unknown serialization type
    return false;
}

// Deserializes one contiguous CDR buffer; throws on malformed input.
template <typename DdsType>
void DeserializeCdrBuffer(char* buffer, size_t length, DdsType& data)
{
    eprosima::fastcdr::FastBuffer fastBuffer(buffer, length);
    eprosima::fastcdr::Cdr cdr(fastBuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, DDS_CDR_TYPE);
    cdr.read_encapsulation();
    // Use free-function deserialize (not operator>>)
    eprosima::fastcdr::deserialize(cdr, data);
}

template <typename DdsType>
bool DeserializeCdr(ibmw_buffer_array_view_t bufferArrayView, DdsType& data)
{
    // Collect total buffer size
    size_t totalSize = 0;
    for (size_t i = 0; i < bufferArrayView.len; ++i) {
        totalSize += bufferArrayView.data[i].len;
    }

    if (totalSize == 0) {
        return false;
    }

    try {
        if (bufferArrayView.len == 1) {
            // Single contiguous buffer — deserialize directly
            DeserializeCdrBuffer(static_cast<char*>(const_cast<void*>(bufferArrayView.data[0].data)),
                                 bufferArrayView.data[0].len, data);
        } else {
            // Multiple buffers: concatenate first
            std::vector<char> combined(totalSize);
            size_t offset = 0;
            for (size_t i = 0; i < bufferArrayView.len; ++i) {
                std::copy_n(static_cast<const char*>(bufferArrayView.data[i].data), bufferArrayView.data[i].len,
                            combined.data() + offset);
                offset += bufferArrayView.data[i].len;
            }
            DeserializeCdrBuffer(combined.data(), totalSize, data);
        }
    } catch (...) {
        return false;
    }

    return true;
}

template <typename DdsType>
bool Deserialize(ibmw_string_view_t serializationType, ibmw_buffer_array_view_t bufferArrayView, void* msg)
{
    std::string_view serType(serializationType.str, serializationType.len);

    if (serType == "json") {
        try {
            util::text::Read(util::text::Parse(bufferArrayView), *static_cast<DdsType*>(msg));
            return true;
        } catch (...) {
            return false;
        }
    }

    if (serType == "cdr") {
        return DeserializeCdr(bufferArrayView, *static_cast<DdsType*>(msg));
    }

    // Unknown serialization type
    return false;
}

// Returns a FastDDS TypeSupport wrapping the appropriate PubSubType.
// The bare type name (without "dds:" prefix) is used for DDS registration.
// Dispatch: types opted-in via IBMW_DDS_PLAIN_TYPE(T) get the
// PlainDdsPubSubType<T> path (is_plain()==true => engages
// FastDDS LoanedMessage / DataSharing zero-copy SHM transport).
// All other types stay on GenericDdsPubSubType<T> (FastCDR-based,
// wire-compatible with every existing IBMW_DDS_REGISTER_CONTEXT_TYPE
// consumer).
template <typename DdsType>
const void* CustomTypeSupport(const std::string& msgTypeName)
{
    static const std::string kBareTypeName = [&msgTypeName]() {
        if (msgTypeName.size() > DDS_TYPE_PREFIX.size() &&
            msgTypeName.substr(0, DDS_TYPE_PREFIX.size()) == DDS_TYPE_PREFIX) {
            return msgTypeName.substr(DDS_TYPE_PREFIX.size());
        }
        return msgTypeName;
    }();
    if constexpr (IsPlainDdsType<DdsType>::value) {
        static const eprosima::fastdds::dds::TypeSupport ts(new PlainDdsPubSubType<DdsType>(kBareTypeName));
        return &ts;
    } else {
        static const eprosima::fastdds::dds::TypeSupport ts(new GenericDdsPubSubType<DdsType>(kBareTypeName));
        return &ts;
    }
}

} // namespace dds_type_support_detail

/**
 * @brief Get TypeSupport for native DDS messages using FastCDR directly.
 *
 * This creates a TypeSupport that provides:
 * - CDR serialization/deserialization via FastCDR operator<< / operator>>
 *   (generated by fastddsgen in CdrAux.hpp/ipp files, post-processed for v1)
 * - JSON conversion using the codecs generated alongside the message definition
 * - No dependency on FastDDS PubSubTypes or FastDDS 3.x API
 *
 * In ibmw, the DDS type system is the primary type system (replacing protobuf).
 * The "cdr" serialization type uses operator<< / operator>> which are
 * generated by fastddsgen (post-processed for FastCDR v1 compatibility).
 *
 * @tparam DdsType The DDS message type (e.g., ibmw::protocols::example::GetFooDataReq)
 * @param typeName Optional explicit type name. If empty, uses DdsTypeName<DdsType>::get().
 * @return Pointer to the TypeSupport structure
 */
template <typename DdsType>
const ibmw_type_support_base_t* GetDdsMessageTypeSupport(const std::string& typeName = "")
{
    static const std::string kMsgTypeName = [&typeName]() {
        std::string name = typeName.empty() ? DdsTypeName<DdsType>::get() : typeName;
        return "dds:" + name;
    }();

    // Supported serialization types
    static const std::string kCdrType = "cdr";
    static const ibmw_string_view_t kSerializationTypes[] = {
        ibmw::util::ToIbmwStringView(kCdrType),
        ibmw::util::ToIbmwStringView("json"),
    };
    static constexpr size_t kNumSerializationTypes = sizeof(kSerializationTypes) / sizeof(kSerializationTypes[0]);

    // Static TypeSupport with CDR serialization support via FastCDR v1
    static const ibmw_type_support_base_t kTs{
        .type_name = [](void* ctx) -> ibmw_string_view_t { return ibmw::util::ToIbmwStringView(kMsgTypeName); },
        .create = [](void* ctx) -> void* { return new DdsType(); },
        .destroy = [](void* ctx, void* msg) { delete static_cast<DdsType*>(msg); },
        .copy = [](void* ctx, const void* from,
                   void* to) { *static_cast<DdsType*>(to) = *static_cast<const DdsType*>(from); },
        .move = [](void* ctx, void* from,
                   void* to) { *static_cast<DdsType*>(to) = std::move(*static_cast<DdsType*>(from)); },
        .serialize = [](void* ctx, ibmw_string_view_t serializationType, const void* msg,
                        const ibmw_buffer_array_allocator_t* allocator, ibmw_buffer_array_t* bufferArray) -> bool {
            return dds_type_support_detail::Serialize<DdsType>(serializationType, msg, allocator, bufferArray);
        },
        .deserialize = [](void* ctx, ibmw_string_view_t serializationType, ibmw_buffer_array_view_t bufferArrayView,
                          void* msg) -> bool {
            return dds_type_support_detail::Deserialize<DdsType>(serializationType, bufferArrayView, msg);
        },
        .serialization_types_supported_num = [](void* ctx) -> size_t { return kNumSerializationTypes; },
        .serialization_types_supported_list = [](void* ctx) -> const ibmw_string_view_t* {
            return kSerializationTypes;
        },
        .custom_type_support_ptr = [](void* ctx) -> const void* {
            return dds_type_support_detail::CustomTypeSupport<DdsType>(kMsgTypeName);
        },
        .msg_min_size = sizeof(DdsType),
        .ctx = nullptr};

    return &kTs;
}

/**
 * @brief Convenience overload: Get TypeSupport with explicit type name string.
 *
 * This is the primary overload used by generated RPC code where the type name
 * is known at code generation time.
 *
 * @tparam DdsType The DDS message type
 * @param typeName The fully-qualified DDS type name
 *                  (e.g., "ibmw::protocols::example::GetFooDataReq")
 * @return Pointer to the TypeSupport structure
 */
template <typename DdsType>
const ibmw_type_support_base_t* GetDdsMessageTypeSupportByName(const std::string& typeName)
{
    return GetDdsMessageTypeSupport<DdsType>(typeName);
}

} // namespace ibmw::dds
