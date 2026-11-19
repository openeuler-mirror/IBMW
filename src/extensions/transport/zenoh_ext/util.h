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
#include <cstring>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

#include "engine/transport/message_frame.h"
#include "engine/service/service_message_frame.h"
#include "zenoh.h"

namespace ibmw::extensions::zenoh_extension {

// A loaned shm buffer. It is dropped unless it is published, also when a
// loan turned out too small or the send failed; the next collection of the
// pool reclaims it.
class ShmLoan {
public:
    ShmLoan() { z_internal_null(&buf_); }
    ~ShmLoan() { Reset(); }
    ShmLoan(const ShmLoan&) = delete;
    ShmLoan& operator=(const ShmLoan&) = delete;

    // Loans `size` bytes, nullptr if the pool cannot. Only when the pool is
    // short, released loans are collected (alloc_gc_defrag collects only when
    // the pool is out of memory, not when it is fragmented) and it is compacted.
    unsigned char* Alloc(const z_loaned_shm_provider_t* provider, size_t size, z_alloc_alignment_t alignment)
    {
        Reset();
        z_buf_layout_alloc_result_t result;
        z_shm_provider_alloc(&result, provider, size, alignment);
        if (result.status != ZC_BUF_LAYOUT_ALLOC_STATUS_OK) {
            z_shm_provider_garbage_collect(provider);
            z_shm_provider_alloc_gc_defrag(&result, provider, size, alignment);
        }
        if (result.status != ZC_BUF_LAYOUT_ALLOC_STATUS_OK) {
            return nullptr;
        }
        buf_ = result.buf;
        return z_shm_mut_data_mut(z_loan_mut(buf_));
    }

    // Hands the buffer over to `payload`.
    void MoveTo(z_owned_bytes_t* payload) { z_bytes_from_shm_mut(payload, z_move(buf_)); }

    void Reset() { z_drop(z_move(buf_)); }

private:
    z_owned_shm_mut_t buf_;
};

// Shm loan size per key, learned from messages that did not fit. Sizes only
// grow and stay within the pool: a message the pool cannot hold is sent over
// the network, and its key keeps loaning the whole pool.
class ShmLoanSizes {
public:
    void Set(const std::string& key, uint64_t size)
    {
        std::unique_lock lock(mutex_);
        sizes_[key] = size;
    }

    uint64_t Get(const std::string& key, uint64_t fallback) const
    {
        std::shared_lock lock(mutex_);
        auto itr = sizes_.find(key);
        return itr == sizes_.end() ? fallback : itr->second;
    }

    // `need` bytes are needed; false if the pool cannot hold them.
    bool Need(const std::string& key, uint64_t need, uint64_t poolSize)
    {
        if (need > poolSize) {
            return false;
        }
        Raise(key, need);
        return true;
    }

    // A loan of `size` was too small: double it, at most to the pool size;
    // false if it already was the whole pool.
    bool Grow(const std::string& key, uint64_t size, uint64_t poolSize)
    {
        if (size >= poolSize) {
            return false;
        }
        Raise(key, size > poolSize / 2 ? poolSize : std::max<uint64_t>(size * 2, 1));
        return true;
    }

private:
    void Raise(const std::string& key, uint64_t size)
    {
        std::unique_lock lock(mutex_);
        auto& cur = sizes_[key];
        cur = std::max(cur, size);
    }

    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, uint64_t> sizes_;
};

inline std::pair<std::shared_ptr<ibmw::util::BufferArrayView>, size_t> SerializeMsgSupportedZenoh(
    runtime::core::transport::MessageFrame& msgWrapper, std::string_view serializationType,
    ibmw::util::BufferArrayAllocatorRef allocator)
{
    auto& serializationCache = msgWrapper.serialization_cache;
    const auto& info = msgWrapper.info;

    auto finditr = serializationCache.find(serializationType);
    if (finditr != serializationCache.end()) {
        return {finditr->second, finditr->second->BufferSize()};
    }
    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>(allocator);
    bool serializeRet = info.msg_type_support_ref.Serialize(serializationType, msgWrapper.msg_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());
    MW_ASSERT(serializeRet, "Serialize failed.");

    return {nullptr, bufferArrayPtr->BufferSize()};
}

inline std::pair<std::shared_ptr<ibmw::util::BufferArrayView>, size_t> SerializeReqSupportedZenoh(
    runtime::core::service::ServiceMessageFrame& invokeWrapper, std::string_view serializationType,
    ibmw::util::BufferArrayAllocatorRef allocator)
{
    const auto& info = invokeWrapper.info;
    auto& reqSerializationCache = invokeWrapper.req_serialization_cache;

    auto findItr = reqSerializationCache.find(serializationType);
    if (findItr != reqSerializationCache.end()) {
        return {findItr->second, findItr->second->BufferSize()};
    }

    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>(allocator);
    bool serializeRet = info.req_type_support_ref.Serialize(serializationType, invokeWrapper.req_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());

    MW_ASSERT(serializeRet, "Serialize failed.");

    return {nullptr, bufferArrayPtr->BufferSize()};
}

inline std::pair<std::shared_ptr<ibmw::util::BufferArrayView>, size_t> SerializeRspSupportedZenoh(
    runtime::core::service::ServiceMessageFrame& invokeWrapper, std::string_view serializationType,
    ibmw::util::BufferArrayAllocatorRef allocator)
{
    const auto& info = invokeWrapper.info;
    auto& rspSerializationCache = invokeWrapper.rsp_serialization_cache;

    auto findItr = rspSerializationCache.find(serializationType);
    if (findItr != rspSerializationCache.end()) {
        return {findItr->second, findItr->second->BufferSize()};
    }

    auto bufferArrayPtr = std::make_unique<ibmw::util::BufferArray>(allocator);
    bool serializeRet = info.rsp_type_support_ref.Serialize(serializationType, invokeWrapper.rsp_ptr,
                                                            bufferArrayPtr->AllocatorNativeHandle(),
                                                            bufferArrayPtr->BufferArrayNativeHandle());

    MW_ASSERT(serializeRet, "Serialize failed.");

    return {nullptr, bufferArrayPtr->BufferSize()};
}

// A frame's length prefix is a uint32: a longer frame cannot be sent.
inline bool FitsFrame(uint64_t frameLen) noexcept
{
    return frameLen <= std::numeric_limits<uint32_t>::max();
}

// Copies the buffers of an already serialized message to `dst`, one after the
// other; `dst` must hold BufferSize() bytes.

inline void CopyBuffers(const ibmw::util::BufferArrayView& buffers, unsigned char* dst)
{
    for (size_t ii = 0; ii < buffers.Size(); ++ii) {
        const auto& buffer = buffers.Data()[ii];
        if (buffer.len == 0) {
            continue; // an empty buffer may have a null data pointer
        }
        std::copy_n(static_cast<const unsigned char*>(buffer.data), buffer.len, dst);
        dst += buffer.len;
    }
}

} // namespace ibmw::extensions::zenoh_extension
