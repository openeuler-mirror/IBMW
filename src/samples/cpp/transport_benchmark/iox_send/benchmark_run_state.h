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

enum class SequenceResult { WARMUP, ACCEPTED, DUPLICATE, OUT_OF_RANGE };

class SequenceAccounting {
public:
    SequenceAccounting(uint32_t messageCount, uint32_t warmupMessages)
        : messageCount_(messageCount), warmupMessages_(warmupMessages), seen_(messageCount, false)
    {}

    bool IsFixedCount() const { return messageCount_ != 0; }
    bool IsWarmup(uint32_t sequence) const { return sequence < warmupMessages_; }

    bool IsExpectedSequence(uint32_t sequence) const
    {
        return !IsFixedCount() || sequence < warmupMessages_ ||
               static_cast<uint64_t>(sequence) - warmupMessages_ < messageCount_;
    }

    SequenceResult Observe(uint32_t sequence)
    {
        if (sequence < warmupMessages_) {
            return SequenceResult::WARMUP;
        }
        ++received_;
        if (haveLastSequence_ && sequence <= lastSequence_) {
            ++outOfOrder_;
        }
        lastSequence_ = sequence;
        haveLastSequence_ = true;

        if (!IsFixedCount()) {
            ++unique_;
            return SequenceResult::ACCEPTED;
        }
        const uint64_t measuredSequence = sequence - warmupMessages_;
        if (measuredSequence >= messageCount_) {
            return SequenceResult::OUT_OF_RANGE;
        }
        if (seen_[measuredSequence]) {
            ++duplicate_;
            return SequenceResult::DUPLICATE;
        }
        seen_[measuredSequence] = true;
        ++unique_;
        return SequenceResult::ACCEPTED;
    }

    uint64_t Received() const { return received_; }
    uint64_t Unique() const { return unique_; }
    uint64_t Duplicate() const { return duplicate_; }
    uint64_t OutOfOrder() const { return outOfOrder_; }
    uint64_t Missing() const { return IsFixedCount() && messageCount_ > unique_ ? messageCount_ - unique_ : 0; }
    bool StrictRunValid(uint64_t invalidPayload, uint64_t invalidTimestamp) const
    {
        return IsFixedCount() && Missing() == 0 && received_ == messageCount_ && duplicate_ == 0 && outOfOrder_ == 0 &&
               invalidPayload == 0 && invalidTimestamp == 0;
    }

private:
    uint32_t messageCount_;
    uint32_t warmupMessages_;
    std::vector<bool> seen_;
    uint64_t received_{0};
    uint64_t unique_{0};
    uint64_t duplicate_{0};
    uint64_t outOfOrder_{0};
    uint32_t lastSequence_{0};
    bool haveLastSequence_{false};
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
            ++invalidTimestamp_;
            return SequenceResult::OUT_OF_RANGE;
        }
        if (sequences_.IsWarmup(sequence)) {
            return sequences_.Observe(sequence);
        }
        if (!payloadValid || !sequences_.IsExpectedSequence(sequence)) {
            ++invalidPayload_;
            return SequenceResult::OUT_OF_RANGE;
        }
        return sequences_.Observe(sequence);
    }

    void RecordInvalidPayload() { ++invalidPayload_; }

    bool IsFixedCount() const { return sequences_.IsFixedCount(); }
    uint64_t Received() const { return sequences_.Received(); }
    uint64_t Unique() const { return sequences_.Unique(); }
    uint64_t Duplicate() const { return sequences_.Duplicate(); }
    uint64_t OutOfOrder() const { return sequences_.OutOfOrder(); }
    uint64_t Missing() const { return sequences_.Missing(); }
    uint64_t InvalidPayload() const { return invalidPayload_; }
    uint64_t InvalidTimestamp() const { return invalidTimestamp_; }
    bool StrictRunValid() const { return sequences_.StrictRunValid(invalidPayload_, invalidTimestamp_); }

private:
    SequenceAccounting sequences_;
    uint64_t invalidPayload_{0};
    uint64_t invalidTimestamp_{0};
};

struct PublisherRunStatus {
    uint64_t attemptedTotal;
    uint64_t attemptedMeasured;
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
