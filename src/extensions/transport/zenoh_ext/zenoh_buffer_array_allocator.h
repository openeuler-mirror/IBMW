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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "c/util/buffer_base.h"

namespace ibmw::util {

class ZenohBufferArrayAllocator {
public:
    ZenohBufferArrayAllocator(uint64_t zShmCapacity, void* zShmHeadPtr)
        : z_shm_capacity_(zShmCapacity), z_shm_cur_ptr_(zShmHeadPtr), base_(GenBase(this))
    {}

    ~ZenohBufferArrayAllocator() = default;
    ZenohBufferArrayAllocator(const ZenohBufferArrayAllocator&) = delete;
    ZenohBufferArrayAllocator& operator=(const ZenohBufferArrayAllocator&) = delete;
    const ibmw_buffer_array_allocator_t* NativeHandle() const { return &base_; }

    bool Reserve(ibmw_buffer_array_t* bufferArray, size_t newCap)
    {
        if (newCap > SIZE_MAX / sizeof(ibmw_buffer_t)) [[unlikely]] {
            return false;
        }

        ibmw_buffer_t* curData = bufferArray->data;

        bufferArray->data = new ibmw_buffer_t[newCap];
        bufferArray->capacity = newCap;

        if (curData) {
            std::copy_n(curData, bufferArray->len, bufferArray->data);
            delete[] curData;
        }

        return true;
    }

    ibmw_buffer_t Allocate(ibmw_buffer_array_t* bufferArray, size_t size)
    {
        void* data = z_shm_cur_ptr_;
        z_shm_cur_ptr_ = static_cast<char*>(z_shm_cur_ptr_) + size;
        z_shm_used_size_ += size;

        if (z_shm_used_size_ > z_shm_capacity_) [[unlikely]] {
            z_is_shm_enough_ = false;
            return ibmw_buffer_t{nullptr, 0};
        }

        if (data == nullptr) [[unlikely]] {
            return ibmw_buffer_t{nullptr, 0};
        }

        if (bufferArray->capacity > bufferArray->len) {
            return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{data, size});
        }

        static constexpr size_t kInitCapacitySzie = 2;
        size_t newCapacity =
            (bufferArray->capacity < kInitCapacitySzie) ? kInitCapacitySzie : (bufferArray->capacity << 1);

        if (!Reserve(bufferArray, newCapacity)) [[unlikely]] {
            return ibmw_buffer_t{nullptr, 0};
        }

        return (bufferArray->data[bufferArray->len++] = ibmw_buffer_t{data, size});
    }

    void Release(ibmw_buffer_array_t* bufferArray)
    {
        if (bufferArray->data) {
            delete[] bufferArray->data;
        }
    }

    bool IsShmEnough() { return z_is_shm_enough_; }

    static const ibmw_buffer_array_allocator_t GenBase(void* ctx)
    {
        return ibmw_buffer_array_allocator_t{
            .reserve = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t newCap) -> bool {
                return static_cast<ZenohBufferArrayAllocator*>(ctx)->Reserve(bufferArray, newCap); //
            },
            .allocate = [](void* ctx, ibmw_buffer_array_t* bufferArray, size_t size) -> ibmw_buffer_t {
                return static_cast<ZenohBufferArrayAllocator*>(ctx)->Allocate(bufferArray, size);
            },
            .release =
                [](void* ctx, ibmw_buffer_array_t* bufferArray) {
                    static_cast<ZenohBufferArrayAllocator*>(ctx)->Release(bufferArray); //
                },
            .ctx = ctx};
    }

private:
    uint64_t z_shm_capacity_;
    uint64_t z_shm_used_size_ = 0;

    void* z_shm_cur_ptr_;

    bool z_is_shm_enough_ = true;

    const ibmw_buffer_array_allocator_t base_;
};

} // namespace ibmw::util
