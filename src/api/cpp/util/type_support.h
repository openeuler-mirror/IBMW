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
#include <memory>
#include <span>

#include "c/util/type_support_base.h"
#include "cpp/util/buffer.h"
#include "cpp/util/string.h"

namespace ibmw::util {

/**
 * @brief TypeSupportRef
 * @note Basic components, priority is given to performance protection. Please check the legality of base_ptr by
 * yourself
 *
 */
class TypeSupportRef {
public:
    TypeSupportRef() = default;
    explicit TypeSupportRef(const ibmw_type_support_base_t* basePtr) : base_ptr_(basePtr) {}
    ~TypeSupportRef() = default;

    explicit operator bool() const { return (base_ptr_ != nullptr); }

    const ibmw_type_support_base_t* NativeHandle() const { return base_ptr_; }

    std::string_view TypeName() const { return ToStdStringView(base_ptr_->type_name(base_ptr_->ctx)); }

    void* Create() const { return base_ptr_->create(base_ptr_->ctx); }

    void Destroy(void* msg) const { base_ptr_->destroy(base_ptr_->ctx, msg); }

    std::shared_ptr<void> CreateSharedPtr() const
    {
        return std::shared_ptr<void>(base_ptr_->create(base_ptr_->ctx),
                                     [basePtr{this->base_ptr_}](void* ptr) { basePtr->destroy(basePtr->ctx, ptr); });
    }

    void Copy(const void* from, void* to) const { base_ptr_->copy(base_ptr_->ctx, from, to); }

    void Move(void* from, void* to) const { base_ptr_->move(base_ptr_->ctx, from, to); }

    bool Serialize(std::string_view serializationType, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
                   ibmw_buffer_array_t* bufferArray) const
    {
        return base_ptr_->serialize(base_ptr_->ctx, ToIbmwStringView(serializationType), msg, allocator, bufferArray);
    }

    bool Deserialize(std::string_view serializationType, ibmw_buffer_array_view_t bufferArrayView, void* msg) const
    {
        return base_ptr_->deserialize(base_ptr_->ctx, ToIbmwStringView(serializationType), bufferArrayView, msg);
    }

    size_t SerializationTypesSupportedNum() const
    {
        return base_ptr_->serialization_types_supported_num(base_ptr_->ctx);
    }

    const ibmw_string_view_t* SerializationTypesSupportedList() const
    {
        return base_ptr_->serialization_types_supported_list(base_ptr_->ctx);
    }

    std::span<const ibmw_string_view_t> SerializationTypesSupportedListSpan() const
    {
        if (base_ptr_ == nullptr || base_ptr_->serialization_types_supported_num == nullptr ||
            base_ptr_->serialization_types_supported_list == nullptr) {
            return {};
        }
        const size_t count = base_ptr_->serialization_types_supported_num(base_ptr_->ctx);
        if (count == 0) {
            return {};
        }
        const auto* serializationTypes = base_ptr_->serialization_types_supported_list(base_ptr_->ctx);
        return serializationTypes == nullptr ? std::span<const ibmw_string_view_t>{}
                                             : std::span<const ibmw_string_view_t>(serializationTypes, count);
    }

    const void* CustomTypeSupportPtr() const { return base_ptr_->custom_type_support_ptr(base_ptr_->ctx); }

    std::string_view DefaultSerializationType() const
    {
        const auto serializationTypes = SerializationTypesSupportedListSpan();
        return serializationTypes.empty() ? std::string_view{} : ToStdStringView(serializationTypes.front());
    }

    bool CheckSerializationTypeSupported(std::string_view serializationType) const
    {
        auto serializationTypeSpan = SerializationTypesSupportedListSpan();
        auto finditr =
            std::find_if(serializationTypeSpan.begin(), serializationTypeSpan.end(),
                         [serializationType](ibmw_string_view_t s) { return serializationType == ToStdStringView(s); });

        return (finditr != serializationTypeSpan.end());
    }

    std::string SimpleSerialize(std::string_view serializationType, const void* msg) const
    {
        ibmw::util::BufferArray bufferArray;

        bool ret = base_ptr_->serialize(base_ptr_->ctx, ToIbmwStringView(serializationType), msg,
                                        bufferArray.AllocatorNativeHandle(), bufferArray.BufferArrayNativeHandle());

        if (ret) {
            return bufferArray.JoinToString();
        }

        return "";
    }

private:
    const ibmw_type_support_base_t* base_ptr_ = nullptr;
};

} // namespace ibmw::util
