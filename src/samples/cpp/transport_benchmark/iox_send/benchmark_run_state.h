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
#include <vector>

namespace ibmw::samples::transport_benchmark::iox_send {

enum class SequenceResult { kWarmup, kAccepted, kDuplicate, kOutOfRange };

class SequenceAccounting {
public:
    SequenceAccounting(uint32_t messageCount, uint32_t warmupMessages)
        : message_count_(messageCount), warmup_messages_(warmupMessages), seen_(messageCount, false)
    {}

    bool IsFixedCount() const { return message_count_ != 0; }
    bool IsWarmup(uint32_t sequence) const { return sequence < warmup_messages_; }

    bool IsExpectedSequence(uint32_t sequence) const
    {
        return !IsFixedCount() || sequence < warmup_messages_ ||
               static_cast<uint64_t>(sequence) - warmup_messages_ < message_count_;
    }

    SequenceResult Observe(uint32_t sequence)
    {
        if (sequence < warmup_messages_) {
            return SequenceResult::kWarmup;
        }
        ++received_;
        if (have_last_sequence_ && sequence <= last_sequence_) {
            ++out_of_order_;
        }
        last_sequence_ = sequence;
        have_last_sequence_ = true;

        if (!IsFixedCount()) {
            ++unique_;
            return SequenceResult::kAccepted;
        }
        const uint64_t measuredSequence = sequence - warmup_messages_;
        if (measuredSequence >= message_count_) {
            return SequenceResult::kOutOfRange;
        }
        if (seen_[measuredSequence]) {
            ++duplicate_;
            return SequenceResult::kDuplicate;
        }
        seen_[measuredSequence] = true;
        ++unique_;
        return SequenceResult::kAccepted;
    }

    uint64_t Received() const { return received_; }
    uint64_t Unique() const { return unique_; }
    uint64_t Duplicate() const { return duplicate_; }
    uint64_t OutOfOrder() const { return out_of_order_; }
    uint64_t Missing() const { return IsFixedCount() && message_count_ > unique_ ? message_count_ - unique_ : 0; }
    bool StrictRunValid(uint64_t invalidPayload, uint64_t invalidTimestamp) const
    {
        return IsFixedCount() && Missing() == 0 && received_ == message_count_ && duplicate_ == 0 &&
               out_of_order_ == 0 && invalidPayload == 0 && invalidTimestamp == 0;
    }

private:
    uint32_t message_count_;
    uint32_t warmup_messages_;
    std::vector<bool> seen_;
    uint64_t received_{0};
    uint64_t unique_{0};
    uint64_t duplicate_{0};
    uint64_t out_of_order_{0};
    uint32_t last_sequence_{0};
    bool have_last_sequence_{false};
};

// Counts only timestamp- and payload-valid, in-range measured arrivals as
// received. Invalid copies never consume sequence state, so a later valid copy
// of the same sequence can still be accepted.
class SubscriberAccounting {
public:
    SubscriberAccounting(uint32_t messageCount, uint32_t warmupMessages) : sequences_(messageCount, warmupMessages) {}

    SequenceResult Observe(uint32_t sequence, bool timestampValid, bool payloadValid)
    {
        if (!timestampValid) {
            ++invalid_timestamp_;
            return SequenceResult::kOutOfRange;
        }
        if (sequences_.IsWarmup(sequence)) {
            return sequences_.Observe(sequence);
        }
        if (!payloadValid || !sequences_.IsExpectedSequence(sequence)) {
            ++invalid_payload_;
            return SequenceResult::kOutOfRange;
        }
        return sequences_.Observe(sequence);
    }

    void RecordInvalidPayload() { ++invalid_payload_; }

    bool IsFixedCount() const { return sequences_.IsFixedCount(); }
    uint64_t Received() const { return sequences_.Received(); }
    uint64_t Unique() const { return sequences_.Unique(); }
    uint64_t Duplicate() const { return sequences_.Duplicate(); }
    uint64_t OutOfOrder() const { return sequences_.OutOfOrder(); }
    uint64_t Missing() const { return sequences_.Missing(); }
    uint64_t InvalidPayload() const { return invalid_payload_; }
    uint64_t InvalidTimestamp() const { return invalid_timestamp_; }
    bool StrictRunValid() const { return sequences_.StrictRunValid(invalid_payload_, invalid_timestamp_); }

private:
    SequenceAccounting sequences_;
    uint64_t invalid_payload_{0};
    uint64_t invalid_timestamp_{0};
};

struct PublisherRunStatus {
    uint64_t attempted_total;
    uint64_t attempted_measured;
    bool completion;
    bool valid;
};

inline PublisherRunStatus MakePublisherRunStatus(uint32_t messageCount, uint32_t warmupMessages,
                                                 uint64_t attemptedTotal, bool durationElapsed)
{
    const uint64_t attemptedMeasured = attemptedTotal > warmupMessages ? attemptedTotal - warmupMessages : 0;
    if (messageCount == 0) {
        return {attemptedTotal, attemptedMeasured, durationElapsed, durationElapsed};
    }
    const uint64_t expectedTotal = static_cast<uint64_t>(warmupMessages) + messageCount;
    const bool complete = attemptedTotal == expectedTotal;
    return {attemptedTotal, attemptedMeasured, complete, complete && attemptedMeasured == messageCount};
}

inline bool ShouldAppendCsv(uint32_t messageCount, bool fixedCountValid)
{
    return messageCount == 0 || fixedCountValid;
}

} // namespace ibmw::samples::transport_benchmark::iox_send
