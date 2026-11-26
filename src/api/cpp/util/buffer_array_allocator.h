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
#include <array>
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
            std::copy_n(curData, bufferArray->len, newData);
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

// Carves buffers back to back from one flat region. There is no alignment
// padding: users send the region as one packet (see the iceoryx transport
// driver), so the buffers must stay contiguous. Implementation detail of the
// flat allocators below, not part of the API.
namespace detail {
class FlatBufferRegion {
public:
    FlatBufferRegion(void* ptr, size_t size) : endPtr_(static_cast<char*>(ptr) + size), curPtr_(ptr) {}

    // Returns false, and remembers it, when size bytes do not fit in what is left.
    bool CanTake(size_t size)
    {
        if (outOfMemory_) [[unlikely]] {
            return false;
        }

        // Compare with the remaining bytes: advancing first forms an out-of-range
        // pointer and wraps around for a huge size.
        if (curPtr_ == nullptr || size > static_cast<size_t>(static_cast<char*>(endPtr_) - static_cast<char*>(curPtr_)))
            [[unlikely]] {
            outOfMemory_ = true;
            return false;
        }
        return true;
    }

    // Takes size bytes; call only after CanTake(size) returned true.
    void* Take(size_t size)
    {
        void* data = curPtr_;
        curPtr_ = static_cast<char*>(curPtr_) + size;
        return data;
    }

    bool IsOutOfMemory() const { return outOfMemory_; }

private:
    void* endPtr_;
    void* curPtr_;

    bool outOfMemory_ = false;
};
} // namespace detail

class FlatBufferArrayAllocator {
public:
    FlatBufferArrayAllocator(void* ptr, size_t size) : region_(ptr, size), base_(GenBase(this)) {}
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
            std::copy_n(curData, bufferArray->len, bufferArray->data);
            delete[] curData;
        }
        return true;
    }

    ibmw_buffer_t Allocate(ibmw_buffer_array_t* bufferArray, size_t size)
    {
        if (!region_.CanTake(size)) [[unlikely]] {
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

        return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{region_.Take(size), size});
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

    bool IsOutOfMemory() const { return region_.IsOutOfMemory(); }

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
    detail::FlatBufferRegion region_;

    const ibmw_buffer_array_allocator_t base_;
};

// Same flat-region behaviour as FlatBufferArrayAllocator, but the first
// INLINE_CAPACITY buffer descriptors live inside this object, so a typical
// message fills its array without touching the heap. Larger arrays move to
// the heap.
// Lifetime: an array filled through this allocator must be released through
// its NativeHandle() (for example by BufferArray) while the allocator is
// alive; FlatBufferArrayAllocator::Release must not be used on it. The
// handle stores this object's address, so it can be neither copied nor moved.
class InlineFlatBufferArrayAllocator {
public:
    static constexpr size_t INLINE_CAPACITY = 2;

    InlineFlatBufferArrayAllocator(void* ptr, size_t size) : region_(ptr, size), base_(GenBase(this)) {}
    ~InlineFlatBufferArrayAllocator() = default;

    InlineFlatBufferArrayAllocator(const InlineFlatBufferArrayAllocator&) = delete;
    InlineFlatBufferArrayAllocator& operator=(const InlineFlatBufferArrayAllocator&) = delete;
    InlineFlatBufferArrayAllocator(InlineFlatBufferArrayAllocator&&) = delete;
    InlineFlatBufferArrayAllocator& operator=(InlineFlatBufferArrayAllocator&&) = delete;

    const ibmw_buffer_array_allocator_t* NativeHandle() const { return &base_; }

    bool Reserve(ibmw_buffer_array_t* bufferArray, size_t newCap)
    {
        // C ABI contract: never shrink, and leave the array unchanged on failure.
        if (newCap <= bufferArray->capacity) {
            return true;
        }
        if (newCap <= INLINE_CAPACITY && TakeInlineStore(bufferArray)) {
            return true;
        }
        return MoveToHeap(bufferArray, newCap);
    }

    ibmw_buffer_t Allocate(ibmw_buffer_array_t* bufferArray, size_t size)
    {
        if (!region_.CanTake(size)) [[unlikely]] {
            return ibmw_buffer_t{nullptr, 0};
        }

        // Grow the array before taking the bytes so a failed grow consumes nothing.
        if (bufferArray->capacity <= bufferArray->len && !TakeInlineStore(bufferArray)) {
            if (bufferArray->capacity > SIZE_MAX / 2) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
            size_t newCapacity =
                (bufferArray->capacity < INLINE_CAPACITY) ? INLINE_CAPACITY : (bufferArray->capacity << 1);
            if (!MoveToHeap(bufferArray, newCapacity)) [[unlikely]] {
                return ibmw_buffer_t{nullptr, 0};
            }
        }

        return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{region_.Take(size), size});
    }

    void Release(ibmw_buffer_array_t* bufferArray)
    {
        FreeStore(bufferArray->data);
        bufferArray->data = nullptr;
        bufferArray->len = 0;
        bufferArray->capacity = 0;
    }

    bool IsOutOfMemory() const { return region_.IsOutOfMemory(); }

private:
    // Points an empty array at the inline store when no other array holds it.
    bool TakeInlineStore(ibmw_buffer_array_t* bufferArray)
    {
        if (bufferArray->data != nullptr || inlineInUse_) {
            return false;
        }
        inlineInUse_ = true;
        bufferArray->data = inlineStore_.data();
        bufferArray->capacity = INLINE_CAPACITY;
        return true;
    }

    bool MoveToHeap(ibmw_buffer_array_t* bufferArray, size_t newCap)
    {
        if (newCap > SIZE_MAX / sizeof(ibmw_buffer_t)) [[unlikely]] {
            return false;
        }

        ibmw_buffer_t* newData;
        try {
            newData = new ibmw_buffer_t[newCap];
        } catch (...) {
            return false;
        }

        std::copy_n(bufferArray->data, bufferArray->len, newData);
        FreeStore(bufferArray->data);
        bufferArray->data = newData;
        bufferArray->capacity = newCap;
        return true;
    }

    // Frees heap storage; the inline store is only marked free again.
    void FreeStore(ibmw_buffer_t* data)
    {
        if (data == inlineStore_.data()) {
            inlineInUse_ = false;
        } else if (data != nullptr) {
            delete[] data;
        }
    }

    static ibmw_buffer_array_allocator_t GenBase(InlineFlatBufferArrayAllocator* self)
    {
        return ibmw_buffer_array_allocator_t{
            .reserve = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t newCap) -> bool {
                return static_cast<InlineFlatBufferArrayAllocator*>(ctx)->Reserve(bufferArray, newCap);
            },
            .allocate = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t size) -> ibmw_buffer_t {
                return static_cast<InlineFlatBufferArrayAllocator*>(ctx)->Allocate(bufferArray, size);
            },
            .release =
                [](void* ctx, ibmw_buffer_array_t* bufferArray) {
                    static_cast<InlineFlatBufferArrayAllocator*>(ctx)->Release(bufferArray); //
                },
            .ctx = self};
    }

    detail::FlatBufferRegion region_;
    std::array<ibmw_buffer_t, INLINE_CAPACITY> inlineStore_{};
    bool inlineInUse_ = false;

    const ibmw_buffer_array_allocator_t base_;
};

} // namespace ibmw::util
