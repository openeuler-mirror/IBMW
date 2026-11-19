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

#include "dds_ext/fastdds_compat.h"
#include "dds_ext/loaned_message.h"

// Compatibility for ReturnCode_t (fastdds 3.x vs fastrtps 2.x)
#if __has_include(<fastdds/dds/core/detail/DDSReturnCode.hpp>)
namespace loaned_msg_compat = eprosima::fastdds::dds;
#else
namespace loaned_msg_compat {
using ReturnCode_t = eprosima::fastrtps::types::ReturnCode_t;
constexpr auto RETCODE_OK = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
} // namespace loaned_msg_compat
#endif

namespace ibmw::extensions::dds_extension {

// ============================================================================
// BorrowLoanedMessage implementation
// ============================================================================

template <typename MsgType>
LoanedMessage<MsgType> BorrowLoanedMessage(eprosima::fastdds::dds::DataWriter* writer, const std::string& topicName,
                                           bool isPlain, const ZeroCopyConfig& config)
{
    // COMPAT mode: always use heap
    if (config.mode == ZeroCopyConfig::Mode::COMPAT) {
        MsgType* fallback = new (std::nothrow) MsgType();
        if (fallback == nullptr) {
            return LoanedMessage<MsgType>(nullptr, isPlain, "Failed to allocate fallback memory");
        }
        return LoanedMessage<MsgType>(fallback, isPlain, "", writer);
    }

    // Non-plain type cannot use loan
    if (!isPlain) {
        if (config.mode == ZeroCopyConfig::Mode::STRICT) {
            return LoanedMessage<MsgType>(nullptr, isPlain, "STRICT mode but type is not Plain");
        }
        MsgType* fallback = new (std::nothrow) MsgType();
        if (fallback == nullptr) {
            return LoanedMessage<MsgType>(nullptr, isPlain, "Failed to allocate fallback memory");
        }
        return LoanedMessage<MsgType>(fallback, isPlain, "Non-Plain type, using fallback", writer);
    }

    // Try loan from DDS
    if (writer == nullptr) {
        if (config.mode == ZeroCopyConfig::Mode::STRICT) {
            return LoanedMessage<MsgType>(nullptr, isPlain, "DataWriter is null");
        }
        MsgType* fallback = new (std::nothrow) MsgType();
        if (fallback == nullptr) {
            return LoanedMessage<MsgType>(nullptr, isPlain, "Failed to allocate fallback memory");
        }
        return LoanedMessage<MsgType>(fallback, isPlain, "DataWriter is null, using fallback");
    }

    void* loanedPtr = nullptr;
    auto ret = writer->loan_sample(loanedPtr);

    if (ret == loaned_msg_compat::RETCODE_OK && loanedPtr != nullptr) {
        return LoanedMessage<MsgType>(loanedPtr, writer, isPlain);
    }

    // Loan failed
    if (config.mode == ZeroCopyConfig::Mode::STRICT) {
        return LoanedMessage<MsgType>(nullptr, isPlain, "Failed to loan sample from DDS");
    }

    MsgType* fallback = new (std::nothrow) MsgType();
    if (fallback == nullptr) {
        return LoanedMessage<MsgType>(nullptr, isPlain, "Failed to allocate fallback memory");
    }
    return LoanedMessage<MsgType>(fallback, isPlain, "Loan failed, using fallback", writer);
}

// ============================================================================
// CanLoanMessages implementation
// ============================================================================

template <typename MsgType>
bool CanLoanMessages(eprosima::fastdds::dds::DataWriter* writer, bool isPlain)
{
    if (writer == nullptr) {
        return false;
    }
    return isPlain;
}

// ============================================================================
// SendLoaned implementation
// ============================================================================

template <typename MsgType>
bool SendLoaned(LoanedMessage<MsgType>&& loaned)
{
    if (!loaned.is_valid()) {
        return false;
    }

    void* msgPtr = loaned.GetRawPointer();
    bool isLoaned = loaned.IsLoaned();
    auto* writer = loaned.GetWriter();

    loaned.MarkPublished();

    if (isLoaned && writer != nullptr) {
        bool success = fastdds_compat::Write(writer, msgPtr);
        if (success) {
            return true;
        }
        writer->discard_loan(msgPtr);
        return false;
    } else {
        if (writer != nullptr) {
            bool success = fastdds_compat::Write(writer, msgPtr);
            delete static_cast<MsgType*>(msgPtr);
            return success;
        } else {
            if (msgPtr != nullptr) {
                delete static_cast<MsgType*>(msgPtr);
            }
            return false;
        }
    }
}

} // namespace ibmw::extensions::dds_extension
