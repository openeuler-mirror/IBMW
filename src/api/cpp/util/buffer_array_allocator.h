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

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "c/util/buffer_base.h"

namespace ibmw::util {

class SimpleBufferArrayAllocator {
public:
    static bool Reserve(ibmw_buffer_array_t* bufferArray, size_t newCap)
    {
        // C ABI contract: never shrink, and leave the array unchanged on failure.
        if (newCap <= bufferArray->capacity) {
            return true;
        }
        if (newCap > SIZE_MAX / sizeof(ibmw_buffer_t)) [[unlikely]] {
            return false;
        }

        ibmw_buffer_t* newData;
        try {
            newData = new ibmw_buffer_t[newCap];
        } catch (...) {
            return false;
        }

        ibmw_buffer_t* curData = bufferArray->data;
        if (curData) {
            memcpy(newData, curData, bufferArray->len * sizeof(ibmw_buffer_t));
            delete[] curData;
        }

        bufferArray->data = newData;
        bufferArray->capacity = newCap;
        return true;
    }

    static ibmw_buffer_t Allocate(ibmw_buffer_array_t* bufferArray, size_t size)
    {
        // Grow the array before allocating the payload so a failed grow cannot leak it.
        if (bufferArray->capacity <= bufferArray->len) [[unlikely]] {
            static constexpr size_t kInitCapacitySize = 2;
            if (bufferArray->capacity > SIZE_MAX / 2) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
            size_t newCapacity =
                (bufferArray->capacity < kInitCapacitySize) ? kInitCapacitySize : (bufferArray->capacity << 1);
            if (!Reserve(bufferArray, newCapacity)) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
        }

        void* data = std::malloc(size);
        if (data == nullptr) [[unlikely]] {
            return ibmw_buffer_t{nullptr, 0};
        }

        return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{data, size});
    }

    static void Release(ibmw_buffer_array_t* bufferArray)
    {
        for (size_t ii = 0; ii < bufferArray->len; ++ii) {
            std::free(bufferArray->data[ii].data);
            bufferArray->data[ii].data = nullptr;
            bufferArray->data[ii].len = 0;
        }

        if (bufferArray->data) {
            delete[] bufferArray->data;
            bufferArray->data = nullptr;
            bufferArray->len = 0;
            bufferArray->capacity = 0;
        }
    }

    static const ibmw_buffer_array_allocator_t* NativeHandle()
    {
        static constexpr ibmw_buffer_array_allocator_t kSimpleBufferArrayAllocator{
            .reserve = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t newCap) -> bool {
                return Reserve(bufferArray, newCap); //
            },
            .allocate = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t size) -> ibmw_buffer_t {
                return Allocate(bufferArray, size);
            },
            .release =
                [](void* ctx, ibmw_buffer_array_t* bufferArray) {
                    Release(bufferArray); //
                },
            .ctx = nullptr};

        return &kSimpleBufferArrayAllocator;
    }
};

class FlatBufferArrayAllocator {
public:
    FlatBufferArrayAllocator(void* ptr, size_t size)
        : end_ptr_(static_cast<char*>(ptr) + size), cur_ptr_(ptr), base_(GenBase(this))
    {}
    ~FlatBufferArrayAllocator() = default;

    FlatBufferArrayAllocator(const FlatBufferArrayAllocator&) = delete;
    FlatBufferArrayAllocator& operator=(const FlatBufferArrayAllocator&) = delete;

    const ibmw_buffer_array_allocator_t* NativeHandle() const { return &base_; }

    static bool Reserve(ibmw_buffer_array_t* bufferArray, size_t newCap)
    {
        // C ABI contract: never shrink, and leave the array unchanged on failure.
        if (newCap <= bufferArray->capacity) {
            return true;
        }
        if (newCap > SIZE_MAX / sizeof(ibmw_buffer_t)) [[unlikely]] {
            return false;
        }

        ibmw_buffer_t* curData = bufferArray->data;
        try {
            bufferArray->data = new ibmw_buffer_t[newCap];
        } catch (...) {
            return false;
        }
        bufferArray->capacity = newCap;

        if (curData) {
            memcpy(bufferArray->data, curData, bufferArray->len * sizeof(ibmw_buffer_t));
            delete[] curData;
        }
        return true;
    }

    ibmw_buffer_t Allocate(ibmw_buffer_array_t* bufferArray, size_t size)
    {
        if (out_of_memory_) [[unlikely]] {
            return ibmw_buffer_t{nullptr, 0};
        }

        // Compare with the remaining bytes: advancing first forms an out-of-range
        // pointer and wraps around for a huge size.
        if (cur_ptr_ == nullptr ||
            size > static_cast<size_t>(static_cast<char*>(end_ptr_) - static_cast<char*>(cur_ptr_))) [[unlikely]] {
            out_of_memory_ = true;
            return ibmw_buffer_t{nullptr, 0};
        }

        // Grow the array before taking the bytes so a failed grow consumes nothing.
        if (bufferArray->capacity <= bufferArray->len) [[unlikely]] {
            static constexpr size_t kInitCapacitySize = 2;
            if (bufferArray->capacity > SIZE_MAX / 2) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
            size_t newCapacity =
                (bufferArray->capacity < kInitCapacitySize) ? kInitCapacitySize : (bufferArray->capacity << 1);
            if (!Reserve(bufferArray, newCapacity)) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
        }

        // No alignment padding: buffers stay contiguous because users send the
        // region as one packet (see the iceoryx transport driver).
        void* data = cur_ptr_;
        cur_ptr_ = static_cast<char*>(cur_ptr_) + size;
        return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{data, size});
    }

    static void Release(ibmw_buffer_array_t* bufferArray)
    {
        for (size_t ii = 0; ii < bufferArray->len; ++ii) {
            bufferArray->data[ii].data = nullptr;
            bufferArray->data[ii].len = 0;
        }

        if (bufferArray->data) {
            delete[] bufferArray->data;
            bufferArray->data = nullptr;
            bufferArray->len = 0;
            bufferArray->capacity = 0;
        }
    }

    bool IsOutOfMemory() const { return out_of_memory_; }

    static ibmw_buffer_array_allocator_t GenBase(void* ctx)
    {
        return ibmw_buffer_array_allocator_t{
            .reserve = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t newCap) -> bool {
                return Reserve(bufferArray, newCap); //
            },
            .allocate = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t size) -> ibmw_buffer_t {
                return static_cast<FlatBufferArrayAllocator*>(ctx)->Allocate(bufferArray, size);
            },
            .release =
                [](void* ctx, ibmw_buffer_array_t* bufferArray) {
                    Release(bufferArray); //
                },
            .ctx = ctx};
    }

private:
    void* end_ptr_;
    void* cur_ptr_;

    bool out_of_memory_ = false;

    const ibmw_buffer_array_allocator_t base_;
};

} // namespace ibmw::util
