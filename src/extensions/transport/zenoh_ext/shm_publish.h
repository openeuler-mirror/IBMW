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

// Sending one length-prefixed frame through a loaned shm buffer, shared by the
// transport and the RPC driver.

#include <cstdint>
#include <exception>
#include <memory>
#include <string>

#include "base/buffer_util.h"
#include "zenoh.h"
#include "zenoh_ext/global.h"
#include "zenoh_ext/util.h"
#include "zenoh_ext/zenoh_buffer_array_allocator.h"
#include "zenoh_ext/zenoh_bus.h"

namespace ibmw::extensions::zenoh_extension {

// Byte size of the uint32 frame length written at the start of every loaned frame.
inline constexpr size_t SHM_FRAME_LEN_PREFIX_SIZE = 4;

enum class ShmSendResult : uint8_t {
    kSent,       // published from shm
    kAbandoned,  // serialization failed for another reason than the loan size: nothing is sent
    kUseNetwork, // the pool cannot hold the frame: send it over the network
};

namespace shm_publish_detail {

// One loaned frame: the frame length, then the header, then the message.
struct ShmFrame {
    ShmLoan loan;
    unsigned char* data = nullptr;
    std::shared_ptr<ibmw::util::BufferArrayView> cache;
    uint64_t header_len = 0;
    uint64_t msg_size = 0;
};

enum class LoanStep : uint8_t {
    kFits,      // the message is written or its cache fits the loan
    kRetry,     // the loan was too small: loan the learned size again
    kPoolShort, // the pool cannot hold the frame
    kAbandon,   // serialization failed, already logged
};

// Loans the learned size for `loanKey`, writes the header and serializes the
// message after it.
template <typename WriteHeader, typename Serialize, typename LogFailure>
LoanStep LoanAndWrite(ZenohBus& bus, ShmLoanSizes& loanSizes, const std::string& loanKey, uint64_t initLoanSize,
                      ShmFrame& frame, WriteHeader& writeHeader, Serialize& serialize, LogFailure& logFailure)
{
    namespace util = ibmw::common::util;
    const uint64_t poolSize = bus.ShmPoolSize();
    // loan a new size shm (a loan that was too small is dropped)
    const uint64_t loanSize = loanSizes.Get(loanKey, initLoanSize);
    frame.data = frame.loan.Alloc(z_loan(bus.shm_provider_), loanSize, bus.alignment_);
    // if shm pool is not enough, use net buffer instead
    if (frame.data == nullptr) {
        return LoanStep::kPoolShort;
    }
    // the first FIXED_LEN bytes hold the length of the frame
    util::BufferOperator bufOper(reinterpret_cast<char*>(frame.data) + SHM_FRAME_LEN_PREFIX_SIZE,
                                 loanSize - SHM_FRAME_LEN_PREFIX_SIZE);
    frame.header_len = writeHeader(bufOper);
    // the msg starts at the (FIXED_LEN + header_len)-th byte
    ibmw::util::ZenohBufferArrayAllocator zAllocator(bufOper.GetRemainingSize(),
                                                     frame.data + frame.header_len + SHM_FRAME_LEN_PREFIX_SIZE);
    if (frame.cache != nullptr) {
        // the cache was loaned its size (Need below): it fits now
        return LoanStep::kFits;
    }
    try {
        auto result = serialize(ibmw::util::BufferArrayAllocatorRef(zAllocator.NativeHandle()));
        frame.msg_size = result.second;
        frame.cache = result.first;
        // Without a cache the message is serialized in place (a short loan throws);
        // a cache that fits is copied in later.
        if (frame.cache == nullptr || frame.msg_size <= bufOper.GetRemainingSize()) {
            return LoanStep::kFits;
        }
        // the cache is too large for the loan: loan the size it needs
        return loanSizes.Need(loanKey, uint64_t{SHM_FRAME_LEN_PREFIX_SIZE} + frame.header_len + frame.msg_size,
                              poolSize)
                   ? LoanStep::kRetry
                   : LoanStep::kPoolShort;
    } catch (const std::exception& e) {
        if (zAllocator.IsShmEnough()) {
            logFailure(e);
            return LoanStep::kAbandon;
        }
        // the shm is not enough, need to expand a double size (within the pool)
        return loanSizes.Grow(loanKey, loanSize, poolSize) ? LoanStep::kRetry : LoanStep::kPoolShort;
    }
}

} // namespace shm_publish_detail

// Publishes one frame from loaned shm. writeHeader(bufOper) writes the frame
// header and returns its length; serialize(allocator) serializes the message
// like the Serialize*SupportedZenoh functions; logFailure(e) logs a
// serialization error that a larger loan would not fix. The loan size learned
// for `loanKey` grows as needed, within the pool.
template <typename WriteHeader, typename Serialize, typename LogFailure>
ShmSendResult SendThroughShm(ZenohBus& bus, ShmLoanSizes& loanSizes, const std::string& loanKey, uint64_t initLoanSize,
                             const z_owned_publisher_t& publisher, WriteHeader&& writeHeader, Serialize&& serialize,
                             LogFailure&& logFailure)
{
    using shm_publish_detail::LoanStep;
    shm_publish_detail::ShmFrame frame;
    LoanStep step = LoanStep::kRetry;
    do {
        step = shm_publish_detail::LoanAndWrite(bus, loanSizes, loanKey, initLoanSize, frame, writeHeader, serialize,
                                                logFailure);
    } while (step == LoanStep::kRetry);
    if (step == LoanStep::kAbandon) {
        return ShmSendResult::kAbandoned;
    }

    // too long for its length prefix: refused by the network path
    if (step == LoanStep::kFits && FitsFrame(frame.header_len + frame.msg_size)) {
        // if has cache, the copy it to shm to replace the serialization
        if (frame.cache != nullptr) {
            CopyBuffers(*frame.cache, frame.data + SHM_FRAME_LEN_PREFIX_SIZE + frame.header_len);
            frame.cache = nullptr;
        }
        // write the frame length (header + msg) on loaned shm, like the non-shm path
        ibmw::common::util::SetBufFromUint32(reinterpret_cast<char*>(frame.data), frame.header_len + frame.msg_size);

        z_owned_bytes_t zPayload;
        frame.loan.MoveTo(&zPayload);
        z_publisher_put(z_loan(publisher), z_move(zPayload), &bus.z_pub_options_);

        // collect shared memory whose reference counting is zero (defragment only when short)
        z_shm_provider_garbage_collect(z_loan(bus.shm_provider_));
        return ShmSendResult::kSent;
    }
    // the loan that did not fit (up to the whole pool) is collected now, not at the next shortage
    frame.loan.Reset();
    z_shm_provider_garbage_collect(z_loan(bus.shm_provider_));
    MW_WARN_INTERVAL(5000, "Zenoh Extension shm pool is not enough, use net buffer instead.");
    return ShmSendResult::kUseNetwork;
}

} // namespace ibmw::extensions::zenoh_extension
