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

#include "dma_broker/internal/kernel/backend.h"
#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/memory/payload_transfer_session.h"
#include "dma_broker/internal/popo/ports/publisher_port_data.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/runtime/runtime.h"
#include <algorithm>
#include <chrono>
#include <climits>
#include <sys/eventfd.h>

namespace dma_broker {
namespace {
std::mutex g_registryMutex;
using Key = std::pair<std::string, uint32_t>;
std::map<Key, std::vector<std::weak_ptr<kernel::Control>>> g_registry;

std::vector<std::shared_ptr<kernel::Control>> ControlsFor(const std::string& shm, uint32_t id)
{
    std::lock_guard<std::mutex> lock(g_registryMutex);
    std::vector<std::shared_ptr<kernel::Control>> result;
    auto it = g_registry.find({shm, id});
    if (it != g_registry.end()) {
        for (auto& weak : it->second) {
            if (auto control = weak.lock()) {
                result.push_back(control);
            }
        }
    }
    return result;
}

std::vector<uint32_t> SelectPools(MemoryManager& memory, uint32_t specialized)
{
    if (specialized != INVALID_POOL_ID) {
        return {specialized};
    }
    std::vector<uint32_t> result;
    auto& mepoo = memory.State()->mepoo;
    for (uint32_t i = 0; i < mepoo.generalPoolCount; ++i) {
        result.push_back(mepoo.generalPoolIds[i]);
    }
    return result;
}

uint64_t NowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

bool KernelPoolOwners::Destroy() noexcept
{
    bool safe = true;
    for (auto& control : controls) {
        if (control && ::ioctl(control->GetFd(), DB_DESTROY) < 0) {
            safe = false;
        }
    }
    if (safe) {
        controls.clear();
    }
    return safe;
}

KernelPublisher::KernelPublisher(MemoryManager& m, const PublisherPortData& port)
    : memory(m), topic(port.topicId), pools(SelectPools(m, port.specializedPoolId))
{
    for (auto pool : pools) {
        auto control = std::make_shared<kernel::Control>();
        DbEndpoint endpoint{DB_ABI, memory.GetPayloadPoolState(pool)->kernelPoolId, topic, 0, 0, 0};
        control->Call(DB_OPEN_PUBLISHER, &endpoint);
        endpoints.emplace(pool, std::move(control));
    }
}

PublisherLoanResult KernelPublisher::GetLoan(const ChunkSettings& settings) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    if (!settings.payloadSize || !settings.payloadAlignment ||
        (settings.payloadAlignment & (settings.payloadAlignment - 1))) {
        return {PublisherLoanError::PAYLOAD_TOO_LARGE, nullptr};
    }
    bool fitting = false;
    for (auto pool : pools) {
        const auto* meta = memory.GetPayloadPoolState(pool);
        if (settings.payloadSize > meta->payloadCapacity || meta->alignment % settings.payloadAlignment) {
            continue;
        }
        if (fitting && !memory.State()->mepoo.allowLargerPoolFallback) {
            break;
        }
        fitting = true;
        DbToken token{};
        if (::ioctl(endpoints.at(pool)->GetFd(), DB_LOAN, &token) < 0) {
            if (errno == EAGAIN) {
                continue;
            }
            return {PublisherLoanError::POOL_NOT_FOUND, nullptr};
        }
        try {
            auto entry = std::make_unique<Loan>();
            entry->header.poolId = pool;
            entry->header.chunkId = token.chunkId;
            entry->header.payloadCapacity = meta->payloadCapacity;
            entry->header.topicId = topic;
            entry->token = token;
            entry->requested = settings.payloadSize;
            entry->pool = pool;
            auto* header = &entry->header;
            const auto payload = memory.GetPayloadMemoryInfo(*header);
            if (!payload.HasPayloadAddress()) {
                throw std::runtime_error("unmapped kernel pool");
            }
            loans.emplace(header, std::move(entry));
            return {PublisherLoanError::OK, header, payload};
        } catch (...) {
            (void)::ioctl(endpoints.at(pool)->GetFd(), DB_CANCEL, &token);
            return {PublisherLoanError::OUT_OF_CHUNKS, nullptr};
        }
    }
    return {fitting ? PublisherLoanError::OUT_OF_CHUNKS : PublisherLoanError::PAYLOAD_TOO_LARGE, nullptr};
}

bool KernelPublisher::Cancel(ChunkHeader& chunk) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    auto it = loans.find(&chunk);
    if (it == loans.end()) {
        return false;
    }
    const auto pool = it->second->pool;
    if (::ioctl(endpoints.at(pool)->GetFd(), DB_CANCEL, &it->second->token) < 0) {
        return false;
    }
    loans.erase(it);
    return true;
}

bool KernelPublisher::Publish(ChunkHeader& chunk, uint32_t bytes, uint64_t sequence) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    auto it = loans.find(&chunk);
    if (it == loans.end() || !bytes || bytes > it->second->requested) {
        return false;
    }
    const auto pool = it->second->pool;
    const auto* meta = memory.GetPayloadPoolState(pool);
    DbFrame frame{};
    frame.token = it->second->token;
    frame.offset = static_cast<uint64_t>(it->second->token.chunkId) * meta->payloadStrideBytes;
    frame.validBytes = bytes;
    frame.sequence = sequence;
    frame.topicId = topic;
    frame.timestampNs = chunk.timestampNs ? chunk.timestampNs : NowNs();
    frame.packetCount = 1;
    frame.packetStride = static_cast<uint32_t>(meta->payloadStrideBytes);
    frame.packetLength[0] = bytes;
    if (::ioctl(endpoints.at(pool)->GetFd(), DB_PUBLISH, &frame) < 0) {
        return false;
    }
    loans.erase(it);
    return true;
}

KernelSubscriber::KernelSubscriber(MemoryManager& m, const SubscriberPortData& port,
                                   const RegistrationResult& registration)
    : memory(m), subscriber(registration.id), maxHeld(port.maxHeld), pools(SelectPools(m, registration.poolId))
{
    uint32_t topic = 0;
    for (const auto& t : m.State()->popo.topics) {
        if (t.active && std::string(t.name) == port.topicName) {
            topic = t.topicId;
            break;
        }
    }
    if (!topic) {
        throw std::runtime_error("kernel subscriber topic missing");
    }
    for (auto pool : pools) {
        auto control = std::make_shared<kernel::Control>();
        DbEndpoint endpoint{DB_ABI,
                            memory.GetPayloadPoolState(pool)->kernelPoolId,
                            topic,
                            port.queueCapacity,
                            std::min(maxHeld, DB_MAX_CHUNKS),
                            0};
        control->Call(DB_OPEN_SUBSCRIBER, &endpoint);
        endpoints.push_back(std::move(control));
    }
    std::lock_guard<std::mutex> lock(g_registryMutex);
    auto& target = g_registry[{m.ControlShmName(), subscriber}];
    if (!target.empty()) {
        throw std::runtime_error("duplicate kernel subscriber facade");
    }
    for (auto& control : endpoints) {
        target.push_back(control);
    }
}

KernelSubscriber::~KernelSubscriber()
{
    std::lock_guard<std::mutex> lock(g_registryMutex);
    g_registry.erase({memory.ControlShmName(), subscriber});
    // Outstanding device uses must be explicitly synchronized/released by the caller.
}

SubscriberTakeResult KernelSubscriber::Take() noexcept
{
    if (held.size() >= maxHeld) {
        return {SubscriberTakeError::TOO_MANY_CHUNKS_HELD, {}};
    }
    for (size_t i = 0; i < endpoints.size(); ++i) {
        const size_t index = (cursor + i) % endpoints.size();
        DbFrame frame{};
        if (::ioctl(endpoints[index]->GetFd(), DB_TAKE, &frame) < 0) {
            if (errno == EAGAIN) {
                continue;
            }
            return {errno == ENOBUFS ? SubscriberTakeError::TOO_MANY_CHUNKS_HELD : SubscriberTakeError::MALFORMED_DATA,
                    {}};
        }
        try {
            return AcceptFrame(index, frame);
        } catch (...) {
            (void)::ioctl(endpoints[index]->GetFd(), DB_RELEASE, &frame.token);
            return {SubscriberTakeError::MALFORMED_DATA, {}};
        }
    }
    return {SubscriberTakeError::TIMEOUT, {}};
}

SubscriberTakeResult KernelSubscriber::AcceptFrame(size_t index, const DbFrame& frame)
{
    const uint32_t pool = pools[index];
    const auto* meta = memory.GetPayloadPoolState(pool);
    if (frame.token.poolId != meta->kernelPoolId || frame.token.chunkId >= meta->chunkCount ||
        frame.validBytes > meta->payloadCapacity || frame.offset != frame.token.chunkId * meta->payloadStrideBytes) {
        throw std::runtime_error("malformed kernel frame");
    }
    Held entry{};
    entry.frame = frame;
    entry.control = endpoints[index];
    entry.header.poolId = pool;
    entry.header.chunkId = frame.token.chunkId;
    entry.header.payloadCapacity = meta->payloadCapacity;
    entry.header.payloadSize = static_cast<uint32_t>(frame.validBytes);
    entry.header.topicId = frame.topicId;
    entry.header.sequence = frame.sequence;
    entry.header.timestampNs = frame.timestampNs;
    entry.payload = memory.GetPayloadMemoryInfo(entry.header);
    if (!entry.payload.HasPayloadAddress()) {
        throw std::runtime_error("unmapped kernel frame");
    }
    entry.ref = {meta->managementStartIndex + frame.token.chunkId, pool, frame.token.chunkId,
                 static_cast<uint32_t>(frame.validBytes), frame.sequence};
    entry.ref.generation = frame.token.generation;
    entry.ref.queuePushNs = frame.queuePushNs;
    entry.ref.waitsetNotifyNs = frame.queuePushNs;
    const SubscriberTakeResult result{SubscriberTakeError::OK, entry.ref, entry.payload, frame.publishTaiNs};
    held.emplace(std::make_pair(pool, frame.token.chunkId), std::move(entry));
    cursor = (index + 1) % endpoints.size();
    return result;
}

const KernelSubscriber::Held* KernelSubscriber::Find(const ChunkRef& ref) const noexcept
{
    auto it = held.find({ref.poolId, ref.chunkId});
    return it != held.end() && ref.generation && it->second.ref.generation == ref.generation &&
                   it->second.ref.sequence == ref.sequence && it->second.ref.payloadSize == ref.payloadSize
               ? &it->second
               : nullptr;
}

bool KernelSubscriber::Release(const ChunkRef& ref) noexcept
{
    const auto* entry = Find(ref);
    if (!entry || ::ioctl(entry->control->GetFd(), DB_RELEASE, &entry->frame.token) < 0) {
        return false;
    }
    held.erase({ref.poolId, ref.chunkId});
    return true;
}

bool KernelSubscriber::Release(const void* address) noexcept
{
    for (const auto& pair : held) {
        if (pair.second.payload.payloadAddress == address) {
            return Release(pair.second.ref);
        }
    }
    return false;
}

bool KernelSubscriber::HasData() noexcept
{
    for (const auto& control : endpoints) {
        pollfd p{control->GetFd(), POLLIN, 0};
        if (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
            return true;
        }
    }
    return false;
}

const uint8_t* KernelSubscriber::Payload(const ChunkRef& ref) const noexcept
{
    const auto* entry = Find(ref);
    return entry && entry->payload.CanCpuAccessDirectly() ? static_cast<const uint8_t*>(entry->payload.payloadAddress)
                                                          : nullptr;
}

const ChunkHeader* KernelSubscriber::Header(const ChunkRef& ref) const noexcept
{
    const auto* entry = Find(ref);
    return entry ? &entry->header : nullptr;
}

bool KernelSubscriber::IsPayloadContiguous(const ChunkRef& ref) const noexcept
{
    const auto* entry = Find(ref);
    return entry && IsKernelFrameContiguous(entry->frame);
}

bool KernelSubscriber::Read(void* destination, size_t capacity, const SubscriberTakeResult& take,
                            PayloadTransferSession& transfer, std::string& error) noexcept
{
    const auto* entry = Find(take.ref);
    if (!entry || !destination || capacity < take.ref.payloadSize) {
        error = "invalid kernel subscriber read";
        return false;
    }
    size_t offset = 0;
    for (uint32_t p = 0; p < entry->frame.packetCount; ++p) {
        auto info = entry->payload;
        info.payloadAddress = static_cast<uint8_t*>(info.payloadAddress) + p * entry->frame.packetStride;
        info.capacityBytes = entry->frame.packetLength[p];
        if (!transfer.Read(static_cast<uint8_t*>(destination) + offset, capacity - offset, info,
                           entry->frame.packetLength[p], error)) {
            return false;
        }
        offset += entry->frame.packetLength[p];
    }
    return offset == take.ref.payloadSize;
}

KernelWaitSet::KernelWaitSet(std::string shmName)
    : shm(std::move(shmName)), event(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK))
{
    if (event < 0) {
        throw std::system_error(errno, std::generic_category(), "waitset eventfd");
    }
}
KernelWaitSet::~KernelWaitSet()
{
    ::close(event);
}
void KernelWaitSet::Signal() noexcept
{
    const uint64_t one = 1;
    (void)::write(event, &one, sizeof(one));
}
bool KernelWaitSet::Attach(uint32_t subscriberId, uint32_t index) noexcept
{
    if (index >= MAX_WAITSET_ATTACHMENTS || ControlsFor(shm, subscriberId).empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (attachments.count(index)) {
        return false;
    }
    attachments.emplace(index, Attachment{subscriberId, false, false});
    Signal();
    return true;
}
bool KernelWaitSet::AttachTrigger(uint32_t triggerId, uint32_t index) noexcept
{
    if (!triggerId || index >= MAX_WAITSET_ATTACHMENTS) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (attachments.count(index)) {
        return false;
    }
    attachments.emplace(index, Attachment{triggerId, true, false});
    Signal();
    return true;
}
bool KernelWaitSet::Trigger(uint32_t triggerId, uint32_t index) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    auto it = attachments.find(index);
    if (it == attachments.end() || !it->second.user || it->second.id != triggerId) {
        return false;
    }
    it->second.ready = true;
    Signal();
    return true;
}
bool KernelWaitSet::Consume(uint32_t triggerId, uint32_t index) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    auto it = attachments.find(index);
    if (it == attachments.end() || !it->second.user || it->second.id != triggerId) {
        return false;
    }
    const bool ready = it->second.ready;
    it->second.ready = false;
    return ready;
}
void KernelWaitSet::Detach() noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    attachments.clear();
    Signal();
}
bool KernelWaitSet::Active(uint32_t index) noexcept
{
    std::lock_guard<std::mutex> lock(mutex);
    auto it = attachments.find(index);
    if (it == attachments.end()) {
        return false;
    }
    if (it->second.user) {
        return it->second.ready;
    }
    for (auto& control : ControlsFor(shm, it->second.id)) {
        pollfd p{control->GetFd(), POLLIN, 0};
        if (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
            return true;
        }
    }
    return false;
}
namespace {
struct WaitPollSources {
    std::vector<pollfd> fds;
    std::vector<std::shared_ptr<kernel::Control>> retained;
    std::vector<uint32_t> indices;
};

template <class Attachments>
void AddSubscriberPollSources(WaitPollSources& sources, const Attachments& snapshot, const std::string& shm)
{
    for (const auto& item : snapshot) {
        if (!item.second.user) {
            for (auto& control : ControlsFor(shm, item.second.id)) {
                sources.retained.push_back(control);
                sources.fds.push_back({control->GetFd(), POLLIN, 0});
                sources.indices.push_back(item.first);
            }
        }
    }
}

template <class Attachments>
Attachments FindReadyAttachments(const Attachments& snapshot, const WaitPollSources& sources)
{
    Attachments ready;
    for (const auto& item : snapshot) {
        if (item.second.user && item.second.ready) {
            ready.emplace(item);
        }
    }
    for (size_t i = 1; i < sources.fds.size(); ++i) {
        if (sources.fds[i].revents & POLLIN) {
            ready.emplace(sources.indices[i - 1], snapshot.at(sources.indices[i - 1]));
        }
    }
    return ready;
}

template <class Attachments>
uint32_t WriteReadyNotifications(const Attachments& ready, WaitNotification* notifications, uint32_t capacity) noexcept
{
    uint32_t count = 0;
    for (const auto& item : ready) {
        if (notifications && count < capacity) {
            WaitNotification n{};
            n.index = item.first;
            n.kind = item.second.user ? WaitNotificationKind::USER_TRIGGER : WaitNotificationKind::SUBSCRIBER_HAS_DATA;
            if (item.second.user) {
                n.triggerId = item.second.id;
            } else {
                n.subscriberId = item.second.id;
            }
            notifications[count] = n;
        }
        ++count;
    }
    return count;
}

bool HasPollError(const std::vector<pollfd>& fds) noexcept
{
    return std::any_of(fds.begin(), fds.end(),
                       [](const pollfd& fd) { return (fd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0; });
}
} // namespace

uint32_t KernelWaitSet::Wait(uint32_t timeout, WaitNotification* notifications, uint32_t capacity) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
    while (true) {
        uint64_t pending;
        (void)::read(event, &pending, sizeof(pending));
        WaitPollSources sources{{{event, POLLIN, 0}}, {}, {}};
        auto& fds = sources.fds;
        std::map<uint32_t, Attachment> snapshot;
        {
            std::lock_guard<std::mutex> lock(mutex);
            snapshot = attachments;
        }
        AddSubscriberPollSources(sources, snapshot, shm);
        (void)::poll(fds.data(), fds.size(), 0);
        const auto ready = FindReadyAttachments(snapshot, sources);
        if (!ready.empty()) {
            return WriteReadyNotifications(ready, notifications, capacity);
        }
        if (timeout == 0 || (timeout != UINT32_MAX && std::chrono::steady_clock::now() >= deadline)) {
            return 0;
        }
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        const int milliseconds = timeout == UINT32_MAX ? -1 : static_cast<int>(std::clamp<int64_t>(left, 0, INT_MAX));
        const int status = ::poll(fds.data(), fds.size(), milliseconds);
        if (status < 0 && errno != EINTR) {
            return 0;
        }
        if (status == 0) {
            return 0;
        }
        if (HasPollError(fds)) {
            return 0;
        }
    }
}
} // namespace dma_broker
