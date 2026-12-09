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

#include "dma_broker/kernel/client.h"
#include "dma_broker/internal/popo/building_blocks/publisher_loan_result.h"
#include "dma_broker/internal/popo/building_blocks/subscriber_take_result.h"
#include "dma_broker/mepoo/chunk_header.h"
#include "dma_broker/mepoo/chunk_settings.h"
#include "dma_broker/popo/wait_set.h"
#include <map>
#include <mutex>
#include <vector>

namespace dma_broker {
class MemoryManager;
struct PublisherPortData;
struct SubscriberPortData;
struct RegistrationResult;
class PayloadTransferSession;

inline bool IsKernelFrameContiguous(const DbFrame& frame) noexcept
{
    if (!frame.packetCount || frame.packetCount > DB_MAX_PACKETS || !frame.packetStride) {
        return false;
    }
    uint64_t valid = 0;
    for (uint32_t packet = 0; packet < frame.packetCount; ++packet) {
        const auto length = frame.packetLength[packet];
        if (!length || length > frame.packetStride) {
            return false;
        }
        if (packet + 1 < frame.packetCount && length != frame.packetStride) {
            return false;
        }
        valid += length;
    }
    return valid == frame.validBytes;
}

class KernelPoolOwners {
public:
    std::vector<std::shared_ptr<kernel::Control>> controls;
    bool Destroy() noexcept;
};

class KernelPublisher {
public:
    KernelPublisher(MemoryManager&, const PublisherPortData&);
    PublisherLoanResult GetLoan(const ChunkSettings&) noexcept;
    bool Cancel(ChunkHeader&) noexcept;
    bool Publish(ChunkHeader&, uint32_t bytes, uint64_t sequence) noexcept;

private:
    struct Loan {
        ChunkHeader header;
        DbToken token;
        uint32_t requested;
        uint32_t pool;
    };
    MemoryManager& memory;
    uint32_t topic;
    std::vector<uint32_t> pools;
    std::map<uint32_t, std::shared_ptr<kernel::Control>> endpoints;
    std::map<ChunkHeader*, std::unique_ptr<Loan>> loans;
    std::mutex mutex;
};

class KernelSubscriber {
public:
    KernelSubscriber(MemoryManager&, const SubscriberPortData&, const RegistrationResult&);
    ~KernelSubscriber();
    SubscriberTakeResult Take() noexcept;
    bool Release(const ChunkRef&) noexcept;
    bool Release(const void*) noexcept;
    bool HasData() noexcept;
    const uint8_t* Payload(const ChunkRef&) const noexcept;
    bool IsPayloadContiguous(const ChunkRef&) const noexcept;
    const ChunkHeader* Header(const ChunkRef&) const noexcept;
    bool Read(void*, size_t, const SubscriberTakeResult&, PayloadTransferSession&, std::string&) noexcept;

private:
    struct Held {
        ChunkHeader header;
        ChunkRef ref;
        PayloadMemoryInfo payload;
        DbFrame frame;
        std::shared_ptr<kernel::Control> control;
    };
    SubscriberTakeResult AcceptFrame(size_t index, const DbFrame& frame);
    const Held* Find(const ChunkRef&) const noexcept;
    MemoryManager& memory;
    uint32_t subscriber, maxHeld;
    std::vector<uint32_t> pools;
    std::vector<std::shared_ptr<kernel::Control>> endpoints;
    std::map<std::pair<uint32_t, uint32_t>, Held> held;
    size_t cursor{0};
};

class KernelWaitSet {
public:
    explicit KernelWaitSet(std::string shmName);
    ~KernelWaitSet();
    bool Attach(uint32_t subscriberId, uint32_t index) noexcept;
    bool AttachTrigger(uint32_t triggerId, uint32_t index) noexcept;
    bool Trigger(uint32_t triggerId, uint32_t index) noexcept;
    bool Consume(uint32_t triggerId, uint32_t index) noexcept;
    void Detach() noexcept;
    uint32_t Wait(uint32_t timeout, WaitNotification*, uint32_t capacity) noexcept;
    bool Active(uint32_t index) noexcept;

private:
    struct Attachment {
        uint32_t id;
        bool user;
        bool ready;
    };
    void Signal() noexcept;
    std::string shm;
    int event;
    std::mutex mutex;
    std::map<uint32_t, Attachment> attachments;
};
} // namespace dma_broker
