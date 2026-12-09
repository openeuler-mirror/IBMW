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

#include "dma_broker/internal/roudi/runtime_registry.h"

namespace dma_broker {

bool RuntimeRegistry::RegisterRuntime(const std::string& appName, uint32_t pid, uint32_t& outRuntimeId) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& runtime : runtimes_) {
        if (runtime.active == 0U) {
            runtime.active = 1U;
            runtime.runtimeId = nextRuntimeId_++;
            if (nextRuntimeId_ == INVALID_RUNTIME_ID || nextRuntimeId_ == 0U) {
                nextRuntimeId_ = 1U;
            }
            runtime.pid = pid;
            runtime.appName = appName;
            outRuntimeId = runtime.runtimeId;
            return true;
        }
    }
    return false;
}

bool RuntimeRegistry::IsActive(uint32_t runtimeId) const noexcept
{
    if (runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& runtime : runtimes_) {
        if (runtime.active && runtime.runtimeId == runtimeId) {
            return true;
        }
    }
    return false;
}

bool RuntimeRegistry::PidFor(uint32_t runtimeId, uint32_t& outPid) const noexcept
{
    outPid = 0U;
    if (runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& runtime : runtimes_) {
        if (runtime.active && runtime.runtimeId == runtimeId && runtime.pid != 0U) {
            outPid = runtime.pid;
            return true;
        }
    }
    return false;
}

std::string RuntimeRegistry::UnregisterRuntime(uint32_t runtimeId) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& runtime : runtimes_) {
        if (runtime.active && runtime.runtimeId == runtimeId) {
            std::string appName = runtime.appName;
            runtime = RuntimeRecord{};
            return appName;
        }
    }
    return {};
}

uint32_t RuntimeRegistry::ActiveRuntimeCount() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t count = 0U;
    for (const auto& runtime : runtimes_) {
        if (runtime.active) {
            ++count;
        }
    }
    return count;
}

} // namespace dma_broker
