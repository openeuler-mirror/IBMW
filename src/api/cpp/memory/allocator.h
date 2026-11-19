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

#include "c/memory/allocator_base.h"
#include "base/exception.h"

namespace ibmw::allocator {

class AllocatorRef {
public:
    AllocatorRef() = default;
    explicit AllocatorRef(const ibmw_allocator_base_t* base_ptr) : base_ptr_(base_ptr) {}
    ~AllocatorRef() = default;

    explicit operator bool() const { return (base_ptr_ != nullptr); }

    const ibmw_allocator_base_t* NativeHandle() const { return base_ptr_; }

    void* GetThreadLocalBuf(size_t buf_size)
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        return base_ptr_->get_thread_local_buf(base_ptr_->ctx, buf_size);
    }

private:
    const ibmw_allocator_base_t* base_ptr_ = nullptr;
};

} // namespace ibmw::allocator
