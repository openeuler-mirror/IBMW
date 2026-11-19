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
#include <string>
#include <vector>

#include "c/util/buffer_base.h"
#include "cpp/util/buffer_array_allocator.h"

namespace ibmw::util {

class BufferArrayAllocatorRef {
public:
    BufferArrayAllocatorRef() = default;
    explicit BufferArrayAllocatorRef(const ibmw_buffer_array_allocator_t* base_ptr) : base_ptr_(base_ptr) {}
    ~BufferArrayAllocatorRef() = default;

    explicit operator bool() const { return (base_ptr_ != nullptr); }

    const ibmw_buffer_array_allocator_t* NativeHandle() const { return base_ptr_; }

    // Returns false if the allocator could not grow the array.
    bool Reserve(ibmw_buffer_array_t* buffer_array, size_t new_cap)
    {
        return base_ptr_->reserve(base_ptr_->ctx, buffer_array, new_cap);
    }

    ibmw_buffer_t Allocate(ibmw_buffer_array_t* buffer_array, size_t size)
    {
        return base_ptr_->allocate(base_ptr_->ctx, buffer_array, size);
    }

    void Release(ibmw_buffer_array_t* buffer_array) { base_ptr_->release(base_ptr_->ctx, buffer_array); }

private:
    const ibmw_buffer_array_allocator_t* base_ptr_ = nullptr;
};

class BufferArray {
public:
    explicit BufferArray(const ibmw_buffer_array_allocator_t* allocator = SimpleBufferArrayAllocator::NativeHandle())
        : buffer_array_(ibmw_buffer_array_t{.data = nullptr, .len = 0, .capacity = 0}), allocator_ptr_(allocator)
    {}

    explicit BufferArray(BufferArrayAllocatorRef allocator)
        : buffer_array_(ibmw_buffer_array_t{.data = nullptr, .len = 0, .capacity = 0}),
          allocator_ptr_(allocator.NativeHandle())
    {}

    ~BufferArray()
    {
        if (allocator_ptr_) {
            allocator_ptr_->release(allocator_ptr_->ctx, &buffer_array_);
        }
    }

    BufferArray(const BufferArray&) = delete;
    BufferArray& operator=(const BufferArray&) = delete;

    const ibmw_buffer_array_t* BufferArrayNativeHandle() const { return &buffer_array_; }
    ibmw_buffer_array_t* BufferArrayNativeHandle() { return &buffer_array_; }

    const ibmw_buffer_array_allocator_t* AllocatorNativeHandle() const { return allocator_ptr_; }

    size_t Size() const { return buffer_array_.len; }

    size_t Capacity() const { return buffer_array_.capacity; }

    ibmw_buffer_t* Data() const { return buffer_array_.data; }

    // Returns false if the allocator could not grow the array.
    bool Reserve(size_t new_cap) { return allocator_ptr_->reserve(allocator_ptr_->ctx, &buffer_array_, new_cap); }

    ibmw_buffer_t NewBuffer(size_t size) { return allocator_ptr_->allocate(allocator_ptr_->ctx, &buffer_array_, size); }

    size_t BufferSize() const
    {
        size_t result = 0;
        for (size_t ii = 0; ii < buffer_array_.len; ++ii) {
            result += buffer_array_.data[ii].len;
        }
        return result;
    }

    std::string JoinToString() const
    {
        std::string result;
        for (size_t ii = 0; ii < buffer_array_.len; ++ii) {
            result +=
                std::string_view(static_cast<const char*>(buffer_array_.data[ii].data), buffer_array_.data[ii].len);
        }
        return result;
    }

private:
    ibmw_buffer_array_t buffer_array_;
    const ibmw_buffer_array_allocator_t* allocator_ptr_;
};

class BufferArrayView {
public:
    explicit BufferArrayView(const std::vector<ibmw_buffer_view_t>& vec)
    {
        buffer_array_view_vec_ = vec;

        SyncCType();
    }

    explicit BufferArrayView(const void* data, size_t len)
    {
        buffer_array_view_vec_.emplace_back(ibmw_buffer_view_t{.data = data, .len = len});

        SyncCType();
    }

    explicit BufferArrayView(ibmw_buffer_t buffer)
    {
        buffer_array_view_vec_.emplace_back(ibmw_buffer_view_t{.data = buffer.data, .len = buffer.len});

        SyncCType();
    }

    explicit BufferArrayView(ibmw_buffer_view_t buffer_view)
    {
        buffer_array_view_vec_.emplace_back(buffer_view);

        SyncCType();
    }

    explicit BufferArrayView(ibmw_buffer_array_view_t buffer_array_view)
    {
        buffer_array_view_vec_.reserve(buffer_array_view.len);
        for (size_t ii = 0; ii < buffer_array_view.len; ++ii) {
            buffer_array_view_vec_.emplace_back(buffer_array_view.data[ii]);
        }

        SyncCType();
    }

    explicit BufferArrayView(ibmw_buffer_array_t buffer_array)
    {
        buffer_array_view_vec_.reserve(buffer_array.len);
        for (size_t ii = 0; ii < buffer_array.len; ++ii) {
            ibmw_buffer_t buffer = buffer_array.data[ii];
            buffer_array_view_vec_.emplace_back(ibmw_buffer_view_t{.data = buffer.data, .len = buffer.len});
        }

        SyncCType();
    }

    explicit BufferArrayView(const BufferArray& buffer_array)
    {
        size_t len = buffer_array.Size();
        ibmw_buffer_t* data = buffer_array.Data();

        buffer_array_view_vec_.reserve(len);
        for (size_t ii = 0; ii < len; ++ii) {
            ibmw_buffer_t buffer = data[ii];
            buffer_array_view_vec_.emplace_back(ibmw_buffer_view_t{.data = buffer.data, .len = buffer.len});
        }

        SyncCType();
    }

    ~BufferArrayView() = default;

    BufferArrayView(const BufferArrayView&) = delete;
    BufferArrayView& operator=(const BufferArrayView&) = delete;

    const ibmw_buffer_array_view_t* NativeHandle() const { return &buffer_array_view_; }
    ibmw_buffer_array_view_t* NativeHandle() { return &buffer_array_view_; }

    size_t Size() const { return buffer_array_view_.len; }

    const ibmw_buffer_view_t* Data() const { return buffer_array_view_.data; }

    size_t BufferSize() const
    {
        size_t result = 0;
        for (size_t ii = 0; ii < buffer_array_view_.len; ++ii) {
            result += buffer_array_view_.data[ii].len;
        }
        return result;
    }

    std::string JoinToString() const
    {
        std::string result;
        result.reserve(BufferSize());

        for (size_t ii = 0; ii < buffer_array_view_.len; ++ii) {
            result += std::string_view(static_cast<const char*>(buffer_array_view_.data[ii].data),
                                       buffer_array_view_.data[ii].len);
        }
        return result;
    }

    std::vector<char> JoinToCharVector() const
    {
        std::vector<char> result;
        result.resize(BufferSize());

        char* p = result.data();
        for (size_t ii = 0; ii < buffer_array_view_.len; ++ii) {
            // memcpy with a null pointer is undefined even for zero bytes.
            if (buffer_array_view_.data[ii].len == 0) {
                continue;
            }
            memcpy(p, buffer_array_view_.data[ii].data, buffer_array_view_.data[ii].len);
            p += buffer_array_view_.data[ii].len;
        }
        return result;
    }

private:
    void SyncCType()
    {
        buffer_array_view_.data = buffer_array_view_vec_.data();
        buffer_array_view_.len = buffer_array_view_vec_.size();
    }

private:
    std::vector<ibmw_buffer_view_t> buffer_array_view_vec_;

    ibmw_buffer_array_view_t buffer_array_view_;
};

} // namespace ibmw::util
