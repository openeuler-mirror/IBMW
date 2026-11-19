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

#include <cstring>
#include <functional>
#include <string>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>

// v2-to-v1 compat: provides CdrSizeCalculator, CdrVersion, MemberId, etc.
#include "type_support/dds/fastcdr_v1_compat.h"

#ifndef IBMW_DDS_HAS_MODERN_FASTDDS
#if __has_include(<fastdds/config.hpp>)
#include <fastdds/config.hpp>
#define IBMW_DDS_HAS_MODERN_FASTDDS 1
#else
#define IBMW_DDS_HAS_MODERN_FASTDDS 0
#endif
#endif

#include <fastdds/dds/topic/TopicDataType.hpp>
#if IBMW_DDS_HAS_MODERN_FASTDDS
#include <fastdds/rtps/common/InstanceHandle.hpp>
#include <fastdds/rtps/common/SerializedPayload.hpp>
namespace ibmw::dds {
namespace rtps_compat = eprosima::fastdds::rtps;
} // namespace ibmw::dds
#else
#include <fastrtps/rtps/common/InstanceHandle.h>
#include <fastrtps/rtps/common/SerializedPayload.h>
namespace ibmw::dds {
namespace rtps_compat = eprosima::fastrtps::rtps;
} // namespace ibmw::dds
#endif

namespace ibmw::dds {

/**
 * @brief Generic FastDDS TopicDataType adapter for DDS IDL types.
 *
 * This template class bridges between FastDDS 2.x TopicDataType interface
 * and FastCDR v1 serialize/deserialize via operator<< / operator>>.
 *
 * The DDS transport driver requires a non-null custom_type_support_ptr
 * to create DataWriters/DataReaders. This class provides that.
 *
 * @tparam DdsType The DDS IDL type (e.g., ibmw::protocols::example::ExampleTopic)
 *                 Must have operator<< / operator>> defined for eprosima::fastcdr::Cdr.
 */
template <typename DdsType>
class GenericDdsPubSubType : public eprosima::fastdds::dds::TopicDataType {
public:
    /**
     * @brief Constructor
     * @param typeName The DDS topic type name (bare name, no "dds:" prefix)
     */
    explicit GenericDdsPubSubType(const std::string& typeName)
    {
#if IBMW_DDS_HAS_MODERN_FASTDDS
        set_name(typeName);
#else
        setName(typeName.c_str());
#endif

        // Estimate max serialized size from a default-constructed instance.
        // Uses our compat CdrSizeCalculator.
        DdsType defaultInstance{};
        eprosima::fastcdr::CdrSizeCalculator calculator(eprosima::fastcdr::CdrVersion::XCDRv2);
        size_t currentAlignment = 0;
        size_t baseSize = calculator.calculate_serialized_size(defaultInstance, currentAlignment);
        // Add encapsulation header (4 bytes) and padding
        const auto typeSize = static_cast<uint32_t>(baseSize) + 4u;
#if IBMW_DDS_HAS_MODERN_FASTDDS
        max_serialized_type_size = typeSize;
#else
        m_typeSize = typeSize;
#endif
        // Minimum size to avoid zero-allocation issues
        if (typeSize < 64u) {
#if IBMW_DDS_HAS_MODERN_FASTDDS
            max_serialized_type_size = 64u;
#else
            m_typeSize = 64u;
#endif
        }

#if IBMW_DDS_HAS_MODERN_FASTDDS
        is_compute_key_provided = false;
#else
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
#endif
    }

    ~GenericDdsPubSubType() override = default;

    // ========== Serialization ==========

#if IBMW_DDS_HAS_MODERN_FASTDDS
    bool serialize(const void* const data, rtps_compat::SerializedPayload_t& payload,
                   eprosima::fastdds::dds::DataRepresentationId_t dataRepresentation) override
#else
    bool serialize(void* data, rtps_compat::SerializedPayload_t* payloadPtr) override
#endif
    {
#if IBMW_DDS_HAS_MODERN_FASTDDS
        static_cast<void>(dataRepresentation);
        const auto* typedData = static_cast<const DdsType*>(data);
#else
        auto* typedData = static_cast<DdsType*>(data);
        auto& payload = *payloadPtr;
#endif

        // Estimate serialized size
        eprosima::fastcdr::CdrSizeCalculator calculator(eprosima::fastcdr::CdrVersion::XCDRv2);
        size_t currentAlignment = 0;
        size_t dataSize = calculator.calculate_serialized_size(*typedData, currentAlignment);
        // Total = encapsulation header (4 bytes) + data
        uint32_t totalSize = static_cast<uint32_t>(dataSize) + 4u;

        // Ensure payload has enough space
        if (payload.max_size < totalSize) {
            payload.reserve(totalSize);
        }

        try {
            eprosima::fastcdr::FastBuffer fastBuffer(reinterpret_cast<char*>(payload.data), payload.max_size);
            eprosima::fastcdr::Cdr cdr(fastBuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN,
#if defined(FASTCDR_VERSION_MAJOR) && FASTCDR_VERSION_MAJOR >= 2
                                       eprosima::fastcdr::DDS_CDR);
#else
                                       eprosima::fastcdr::Cdr::DDS_CDR);
#endif

            // Write encapsulation header
            cdr.serialize_encapsulation();

            // Serialize using the explicit free-function specialization
            // (not operator<< which in v1 calls data.serialize(cdr) member function)
            eprosima::fastcdr::serialize(cdr, *typedData);

            payload.length = static_cast<uint32_t>(ibmw::fastcdr_compat::get_serialized_data_length(cdr));
            payload.encapsulation = cdr.endianness() == eprosima::fastcdr::Cdr::BIG_ENDIANNESS ? CDR_BE : CDR_LE;
        } catch (...) {
            return false;
        }

        return true;
    }

#if IBMW_DDS_HAS_MODERN_FASTDDS
    bool deserialize(rtps_compat::SerializedPayload_t& payload, void* data) override
#else
    bool deserialize(rtps_compat::SerializedPayload_t* payloadPtr, void* data) override
#endif
    {
#if !IBMW_DDS_HAS_MODERN_FASTDDS
        auto& payload = *payloadPtr;
#endif
        auto* typedData = static_cast<DdsType*>(data);

        try {
            eprosima::fastcdr::FastBuffer fastBuffer(reinterpret_cast<char*>(payload.data), payload.length);
            eprosima::fastcdr::Cdr cdr(fastBuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN,
#if defined(FASTCDR_VERSION_MAJOR) && FASTCDR_VERSION_MAJOR >= 2
                                       eprosima::fastcdr::DDS_CDR);
#else
                                       eprosima::fastcdr::Cdr::DDS_CDR);
#endif

            // Read encapsulation header
            cdr.read_encapsulation();

            // Deserialize using the explicit free-function specialization
            // (not operator>> which in v1 calls data.deserialize(cdr) member function)
            eprosima::fastcdr::deserialize(cdr, *typedData);
        } catch (...) {
            return false;
        }

        return true;
    }

    // ========== Size provider ==========

    static uint32_t EstimateSerializedSize(const DdsType& data)
    {
        eprosima::fastcdr::CdrSizeCalculator calculator(eprosima::fastcdr::CdrVersion::XCDRv2);
        size_t currentAlignment = 0;
        size_t dataSize = calculator.calculate_serialized_size(data, currentAlignment);
        return static_cast<uint32_t>(dataSize) + 4u; // + encapsulation header
    }

#if IBMW_DDS_HAS_MODERN_FASTDDS
    uint32_t calculate_serialized_size(const void* const data,
                                       eprosima::fastdds::dds::DataRepresentationId_t dataRepresentation) override
    {
        static_cast<void>(dataRepresentation);
        return EstimateSerializedSize(*static_cast<const DdsType*>(data));
    }

    void* create_data() override { return new DdsType(); }

    void delete_data(void* data) override { delete static_cast<DdsType*>(data); }

    bool compute_key(rtps_compat::SerializedPayload_t& /*payload*/, rtps_compat::InstanceHandle_t& /*ihandle*/,
                     bool /*forceMd5*/ = false) override
    {
        return false;
    }

    bool compute_key(const void* const /*data*/, rtps_compat::InstanceHandle_t& /*ihandle*/,
                     bool /*forceMd5*/ = false) override
    {
        return false;
    }
#else
    std::function<uint32_t()> getSerializedSizeProvider(void* data) override
    {
        auto* typedData = static_cast<DdsType*>(data);
        return [typedData]() -> uint32_t { return EstimateSerializedSize(*typedData); };
    }

    // ========== Memory management ==========

    void* createData() override { return new DdsType(); }

    void deleteData(void* data) override { delete static_cast<DdsType*>(data); }

    // ========== Key support (not used for keyless types) ==========

    bool getKey(void* /*data*/, rtps_compat::InstanceHandle_t* /*ihandle*/, bool /*forceMd5*/) override
    {
        return false;
    }
#endif
};

} // namespace ibmw::dds
