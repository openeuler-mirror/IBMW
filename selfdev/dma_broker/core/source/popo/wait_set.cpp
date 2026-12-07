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

#include "dma_broker/popo/wait_set.h"
#include "dma_broker/internal/kernel/backend.h"

#include "dma_broker/constants.h"
#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/waitset/wait_set_control.h"
#include "dma_broker/internal/popo/waitset/wait_set_data.h"

#include <semaphore.h>
#include <time.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

namespace dma_broker {
namespace {
WaitNotificationKind NotificationKindFromStorage(uint8_t kind) noexcept
{
    switch (static_cast<WaitSetAttachmentKind>(kind)) {
        case WaitSetAttachmentKind::SUBSCRIBER_HAS_DATA:
            return WaitNotificationKind::SUBSCRIBER_HAS_DATA;
        case WaitSetAttachmentKind::USER_TRIGGER:
            return WaitNotificationKind::USER_TRIGGER;
        case WaitSetAttachmentKind::SERVER_HAS_REQUEST:
            return WaitNotificationKind::SERVER_HAS_REQUEST;
        case WaitSetAttachmentKind::CLIENT_HAS_RESPONSE:
            return WaitNotificationKind::CLIENT_HAS_RESPONSE;
        case WaitSetAttachmentKind::NONE:
        default:
            return WaitNotificationKind::NONE;
    }
}

timespec MakeDeadline(uint32_t timeoutMs) noexcept
{
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += static_cast<time_t>(timeoutMs / 1000U);
    deadline.tv_nsec += static_cast<long>((timeoutMs % 1000U) * 1000000U);
    if (deadline.tv_nsec >= 1000000000L) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000L;
    }
    return deadline;
}

uint64_t SteadyNowNs() noexcept
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

class WaiterRegistration {
public:
    explicit WaiterRegistration(WaitSetData* waitset) noexcept : waitset_(waitset)
    {
        if (waitset_) {
            waitset_->waiterCount.fetch_add(1U, std::memory_order_acq_rel);
        }
    }

    ~WaiterRegistration() noexcept
    {
        if (waitset_) {
            waitset_->waiterCount.fetch_sub(1U, std::memory_order_acq_rel);
        }
    }

    WaiterRegistration(const WaiterRegistration&) = delete;
    WaiterRegistration& operator=(const WaiterRegistration&) = delete;

private:
    WaitSetData* waitset_{nullptr};
};
} // namespace

class WaitSet::Impl {
public:
    Impl(std::string shmName, uint32_t ownerRuntimeId) noexcept
        : memory_(std::move(shmName)), control_(memory_), ownerRuntimeId_(ownerRuntimeId)
    {
        if (ownerRuntimeId_ == INVALID_RUNTIME_ID || ownerRuntimeId_ == 0U) {
            error_ = "invalid waitset owner runtime id";
            return;
        }
        if (!memory_.IsValid()) {
            error_ = memory_.Error();
            return;
        }
        if (memory_.KernelManaged()) {
            try {
                kernel_ = std::make_unique<KernelWaitSet>(memory_.ControlShmName());
            } catch (const std::exception& e) {
                error_ = e.what();
            }
        } else {
            control_.Allocate(ownerRuntimeId_, waitsetId_, waitsetSlot_, error_);
        }
    }

    ~Impl() noexcept { control_.Release(waitsetId_, waitsetSlot_); }

    bool IsValid() const noexcept { return error_.empty(); }

    const std::string& Error() const noexcept { return error_; }

    bool AttachSubscriber(uint32_t subscriberId, uint32_t index) noexcept
    {
        return IsValid() && (kernel_ ? kernel_->Attach(subscriberId, index)
                                     : control_.AttachSubscriber(waitsetId_, waitsetSlot_, subscriberId, index));
    }

    bool AttachServer(uint32_t serverId, uint32_t index) noexcept
    {
        return IsValid() && !kernel_ && control_.AttachServer(waitsetId_, waitsetSlot_, serverId, index);
    }

    bool AttachClient(uint32_t clientId, uint32_t index) noexcept
    {
        return IsValid() && !kernel_ && control_.AttachClient(waitsetId_, waitsetSlot_, clientId, index);
    }

    bool AttachUserTrigger(uint32_t triggerId, uint32_t index) noexcept
    {
        return IsValid() && (kernel_ ? kernel_->AttachTrigger(triggerId, index)
                                     : control_.AttachUserTrigger(waitsetId_, waitsetSlot_, triggerId, index));
    }

    bool TriggerUserNotification(uint32_t triggerId, uint32_t index) noexcept
    {
        return IsValid() && (kernel_ ? kernel_->Trigger(triggerId, index)
                                     : control_.TriggerUserNotification(waitsetId_, waitsetSlot_, triggerId, index));
    }

    bool ConsumeUserNotification(uint32_t triggerId, uint32_t index) noexcept
    {
        return IsValid() && (kernel_ ? kernel_->Consume(triggerId, index)
                                     : control_.ConsumeUserNotification(waitsetId_, waitsetSlot_, triggerId, index));
    }

    void DetachAll() noexcept
    {
        if (kernel_) {
            kernel_->Detach();
            return;
        }
        control_.DetachAll(waitsetId_, waitsetSlot_);
    }

    bool Wait(uint32_t timeoutMs) noexcept { return Wait(timeoutMs, nullptr, 0U) > 0U; }

    uint32_t Wait(uint32_t timeoutMs, WaitNotification* notifications, uint32_t capacity) noexcept
    {
        lastWaitProfile_ = WaitProfile{};
        const uint64_t waitCallBeginNs = SteadyNowNs();
        if (kernel_) {
            const auto count = kernel_->Wait(timeoutMs, notifications, capacity);
            lastWaitProfile_.activeCount = count;
            lastWaitProfile_.timedOut = count == 0;
            FinishWaitProfile(waitCallBeginNs);
            return count;
        }
        auto* waitset = CurrentWaitSet();
        if (!IsValid() || !waitset) {
            FinishWaitProfile(waitCallBeginNs);
            return 0U;
        }
        const WaiterRegistration waiterRegistration{waitset};

        const uint64_t precheckBeginNs = SteadyNowNs();
        if (HasActiveNotification(*waitset)) {
            const uint64_t collectBeginNs = SteadyNowNs();
            const uint32_t count = CollectActiveNotifications(*waitset, notifications, capacity);
            const uint64_t collectEndNs = SteadyNowNs();
            lastWaitProfile_.precheckUs = NsDeltaUs(precheckBeginNs, collectBeginNs);
            lastWaitProfile_.collectActiveUs = NsDeltaUs(collectBeginNs, collectEndNs);
            lastWaitProfile_.activeCount = count;
            lastWaitProfile_.fastPath = 1U;
            FinishWaitProfile(waitCallBeginNs);
            return count;
        }
        const uint64_t precheckEndNs = SteadyNowNs();
        lastWaitProfile_.precheckUs = NsDeltaUs(precheckBeginNs, precheckEndNs);

        if (timeoutMs == 0U) {
            lastWaitProfile_.timedOut = 1U;
            FinishWaitProfile(waitCallBeginNs);
            return 0U;
        }

        if (timeoutMs == UINT32_MAX) {
            return WaitForNotification(*waitset, nullptr, notifications, capacity, waitCallBeginNs);
        }
        const auto deadline = MakeDeadline(timeoutMs);
        return WaitForNotification(*waitset, &deadline, notifications, capacity, waitCallBeginNs);
    }

    bool IsActive(uint32_t index) const noexcept
    {
        if (kernel_) {
            return kernel_->Active(index);
        }
        const auto* waitset = CurrentWaitSet();
        if (!waitset || index >= MAX_WAITSET_ATTACHMENTS) {
            return false;
        }
        return waitset->activeNotifications[index].load(std::memory_order_acquire) != 0U;
    }

    WaitProfile LastWaitProfile() const noexcept { return lastWaitProfile_; }

private:
    static uint64_t NsDeltaUs(uint64_t beginNs, uint64_t endNs) noexcept
    {
        return endNs > beginNs ? ((endNs - beginNs) / 1000ULL) : 0ULL;
    }

    void FinishWaitProfile(uint64_t waitCallBeginNs) noexcept
    {
        lastWaitProfile_.waitCallUs = NsDeltaUs(waitCallBeginNs, SteadyNowNs());
    }

    WaitSetData* CurrentWaitSet() noexcept { return control_.CurrentWaitSet(waitsetId_, waitsetSlot_); }

    const WaitSetData* CurrentWaitSet() const noexcept { return control_.CurrentWaitSet(waitsetId_, waitsetSlot_); }

    static bool HasActiveNotification(const WaitSetData& waitset) noexcept
    {
        for (const auto& active : waitset.activeNotifications) {
            if (active.load(std::memory_order_acquire) != 0U) {
                return true;
            }
        }
        return false;
    }

    uint32_t WaitForNotification(WaitSetData& waitset, const timespec* deadline, WaitNotification* notifications,
                                 uint32_t capacity, uint64_t waitCallBeginNs) noexcept
    {
        while (true) {
            const uint64_t semWaitBeginNs = SteadyNowNs();
            int status;
            do {
                status = deadline ? sem_timedwait(&waitset.notify, deadline) : sem_wait(&waitset.notify);
            } while (status != 0 && errno == EINTR);
            lastWaitProfile_.semWaitUs += NsDeltaUs(semWaitBeginNs, SteadyNowNs());
            if (status != 0) {
                lastWaitProfile_.timedOut = 1U;
                FinishWaitProfile(waitCallBeginNs);
                return 0U;
            }
            if (HasActiveNotification(waitset)) {
                const uint64_t collectBeginNs = SteadyNowNs();
                const uint32_t count = CollectActiveNotifications(waitset, notifications, capacity);
                const uint64_t collectEndNs = SteadyNowNs();
                lastWaitProfile_.collectActiveUs += NsDeltaUs(collectBeginNs, collectEndNs);
                lastWaitProfile_.activeCount = count;
                FinishWaitProfile(waitCallBeginNs);
                return count;
            }
        }
    }

    static WaitNotification MakeNotification(uint32_t index, WaitNotificationKind kind, uint32_t id) noexcept
    {
        WaitNotification notification{};
        notification.index = index;
        notification.kind = kind;
        switch (kind) {
            case WaitNotificationKind::SUBSCRIBER_HAS_DATA:
                notification.subscriberId = id;
                break;
            case WaitNotificationKind::USER_TRIGGER:
                notification.triggerId = id;
                break;
            case WaitNotificationKind::SERVER_HAS_REQUEST:
                notification.serverId = id;
                break;
            case WaitNotificationKind::CLIENT_HAS_RESPONSE:
                notification.clientId = id;
                break;
            default:
                break;
        }
        return notification;
    }

    static uint32_t CollectActiveNotifications(const WaitSetData& waitset, WaitNotification* notifications,
                                               uint32_t capacity) noexcept
    {
        uint32_t count = 0U;
        for (uint32_t i = 0U; i < MAX_WAITSET_ATTACHMENTS; ++i) {
            const auto kind = NotificationKindFromStorage(waitset.attachmentKinds[i].load(std::memory_order_acquire));
            const uint32_t id = waitset.attachmentIds[i].load(std::memory_order_acquire);
            if (kind == WaitNotificationKind::NONE || id == 0U ||
                waitset.activeNotifications[i].load(std::memory_order_acquire) == 0U) {
                continue;
            }
            if (notifications && count < capacity) {
                notifications[count] = MakeNotification(i, kind, id);
            }
            ++count;
        }
        return count;
    }

    MemoryManager memory_;
    WaitSetControl control_;
    uint32_t ownerRuntimeId_{INVALID_RUNTIME_ID};
    uint32_t waitsetId_{INVALID_WAITSET_ID};
    uint32_t waitsetSlot_{INVALID_WAITSET_SLOT};
    WaitProfile lastWaitProfile_{};
    std::string error_;
    std::unique_ptr<KernelWaitSet> kernel_;
};

WaitSet::WaitSet(std::string shmName, uint32_t ownerRuntimeId) noexcept
    : impl_(std::make_unique<Impl>(std::move(shmName), ownerRuntimeId))
{}

WaitSet::~WaitSet() noexcept = default;
WaitSet::WaitSet(WaitSet&&) noexcept = default;
WaitSet& WaitSet::operator=(WaitSet&&) noexcept = default;

bool WaitSet::IsValid() const noexcept
{
    return impl_ && impl_->IsValid();
}

const std::string& WaitSet::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->Error() : empty;
}

bool WaitSet::AttachSubscriber(uint32_t subscriberId, uint32_t index) noexcept
{
    return impl_ && impl_->AttachSubscriber(subscriberId, index);
}

bool WaitSet::AttachServer(uint32_t serverId, uint32_t index) noexcept
{
    return impl_ && impl_->AttachServer(serverId, index);
}

bool WaitSet::AttachClient(uint32_t clientId, uint32_t index) noexcept
{
    return impl_ && impl_->AttachClient(clientId, index);
}

bool WaitSet::AttachUserTrigger(uint32_t triggerId, uint32_t index) noexcept
{
    return impl_ && impl_->AttachUserTrigger(triggerId, index);
}

bool WaitSet::TriggerUserNotification(uint32_t triggerId, uint32_t index) noexcept
{
    return impl_ && impl_->TriggerUserNotification(triggerId, index);
}

bool WaitSet::ConsumeUserNotification(uint32_t triggerId, uint32_t index) noexcept
{
    return impl_ && impl_->ConsumeUserNotification(triggerId, index);
}

void WaitSet::DetachAll() noexcept
{
    if (impl_) {
        impl_->DetachAll();
    }
}

bool WaitSet::Wait(uint32_t timeoutMs) noexcept
{
    return impl_ && impl_->Wait(timeoutMs);
}

uint32_t WaitSet::Wait(uint32_t timeoutMs, WaitNotification* notifications, uint32_t capacity) noexcept
{
    return impl_ ? impl_->Wait(timeoutMs, notifications, capacity) : 0U;
}

bool WaitSet::IsActive(uint32_t index) const noexcept
{
    return impl_ && impl_->IsActive(index);
}

WaitProfile WaitSet::LastWaitProfile() const noexcept
{
    return impl_ ? impl_->LastWaitProfile() : WaitProfile{};
}

} // namespace dma_broker
