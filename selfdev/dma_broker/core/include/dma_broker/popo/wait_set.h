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

#ifndef DMA_BROKER_POPO_WAIT_SET_HPP
#define DMA_BROKER_POPO_WAIT_SET_HPP

#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

enum class WaitNotificationKind : uint8_t {
    NONE = 0U,
    SUBSCRIBER_HAS_DATA = 1U,
    USER_TRIGGER = 2U,
    SERVER_HAS_REQUEST = 3U,
    CLIENT_HAS_RESPONSE = 4U,
};

struct WaitNotification {
    uint32_t index{0U};
    uint32_t subscriberId{0U};
    uint32_t triggerId{0U};
    uint32_t serverId{0U};
    uint32_t clientId{0U};
    WaitNotificationKind kind{WaitNotificationKind::NONE};
};

struct WaitProfile {
    uint64_t waitCallUs{0U};
    uint64_t precheckUs{0U};
    uint64_t semWaitUs{0U};
    uint64_t collectActiveUs{0U};
    uint64_t activeCount{0U};
    uint32_t fastPath{0U};
    uint32_t timedOut{0U};
};

// Public waitset facade for subscriber HAS_DATA notifications. It is a small
// iceoryx-inspired API: applications attach subscriber ids, wait for data, and
// then query which attachment index became active.
class WaitSet {
public:
    WaitSet(std::string shmName, uint32_t ownerRuntimeId) noexcept;
    ~WaitSet() noexcept;

    WaitSet(const WaitSet&) = delete;
    WaitSet& operator=(const WaitSet&) = delete;
    WaitSet(WaitSet&&) noexcept;
    WaitSet& operator=(WaitSet&&) noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    bool AttachSubscriber(uint32_t subscriberId, uint32_t index) noexcept;
    bool AttachServer(uint32_t serverId, uint32_t index) noexcept;
    bool AttachClient(uint32_t clientId, uint32_t index) noexcept;
    bool AttachUserTrigger(uint32_t triggerId, uint32_t index) noexcept;
    bool TriggerUserNotification(uint32_t triggerId, uint32_t index) noexcept;
    bool ConsumeUserNotification(uint32_t triggerId, uint32_t index) noexcept;
    void DetachAll() noexcept;

    bool Wait(uint32_t timeoutMs) noexcept;
    uint32_t Wait(uint32_t timeoutMs, WaitNotification* notifications, uint32_t capacity) noexcept;
    bool IsActive(uint32_t index) const noexcept;
    WaitProfile LastWaitProfile() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_WAIT_SET_HPP
