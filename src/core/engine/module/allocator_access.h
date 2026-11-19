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

#include <cstdlib>

#include "c/memory/allocator_base.h"

namespace ibmw::runtime::core::allocator {

class AllocatorAccess {
public:
    explicit AllocatorAccess() : base_(GenBase(this)) {}
    ~AllocatorAccess() = default;

    AllocatorAccess(const AllocatorAccess&) = delete;
    AllocatorAccess& operator=(const AllocatorAccess&) = delete;

    const ibmw_allocator_base_t* NativeHandle() const { return &base_; }

private:
    static void* GetThreadLocalBuf(size_t bufSize)
    {
        constexpr size_t kMaxThreadLocalBufSize = 1024 * 1024 * 16;
        constexpr size_t kMinThreadLocalBufSize = 1024 * 4;

        if (bufSize > kMaxThreadLocalBufSize) {
            return nullptr;
        }

        struct Buf {
            // A failed allocation leaves size 0, so the next call tries again.
            Buf() : buf(malloc(kMinThreadLocalBufSize)), size(buf != nullptr ? kMinThreadLocalBufSize : 0) {}
            ~Buf()
            {
                if (buf != nullptr) {
                    free(buf);
                }
            }
            void* buf;
            size_t size;
        };

        thread_local Buf threadLocalBuf;

        if (threadLocalBuf.buf != nullptr && threadLocalBuf.size >= bufSize) {
            return threadLocalBuf.buf;
        }

        if (threadLocalBuf.buf != nullptr) {
            free(threadLocalBuf.buf);
        }

        size_t newSize = kMinThreadLocalBufSize;
        while (newSize < bufSize) {
            newSize <<= 1;
        }

        threadLocalBuf.buf = malloc(newSize);
        // On failure the caller gets nullptr and the next call tries again.
        threadLocalBuf.size = threadLocalBuf.buf != nullptr ? newSize : 0;
        return threadLocalBuf.buf;
    }

    static ibmw_allocator_base_t GenBase(void* ctx)
    {
        return ibmw_allocator_base_t{.struct_size = sizeof(ibmw_allocator_base_t),
                                     .get_thread_local_buf = [](void* ctx, size_t bufSize) -> void* {
                                         return AllocatorAccess::GetThreadLocalBuf(bufSize);
                                     },
                                     .ctx = ctx};
    }

private:
    const ibmw_allocator_base_t base_;
};

} // namespace ibmw::runtime::core::allocator
