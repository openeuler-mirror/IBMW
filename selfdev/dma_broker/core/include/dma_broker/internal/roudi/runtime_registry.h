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

#ifndef DMA_BROKER_INTERNAL_ROUDI_RUNTIME_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_ROUDI_RUNTIME_REGISTRY_HPP

#include "dma_broker/constants.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

namespace dma_broker {

struct RuntimeRecord {
    uint32_t active{0U};
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t pid{0U};
    std::string appName;
};

// Broker-local process/runtime table. It mirrors the iceoryx ProcessManager
// ownership idea without placing control-plane fds inside shared memory.
class RuntimeRegistry {
public:
    bool RegisterRuntime(const std::string& appName, uint32_t pid, uint32_t& outRuntimeId) noexcept;
    bool IsActive(uint32_t runtimeId) const noexcept;
    bool PidFor(uint32_t runtimeId, uint32_t& outPid) const noexcept;
    std::string UnregisterRuntime(uint32_t runtimeId) noexcept;
    uint32_t ActiveRuntimeCount() const noexcept;

private:
    mutable std::mutex mutex_;
    std::array<RuntimeRecord, MAX_RUNTIMES> runtimes_{};
    uint32_t nextRuntimeId_{1U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_RUNTIME_REGISTRY_HPP
