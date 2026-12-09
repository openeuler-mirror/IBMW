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

#ifndef DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PROCESS_INTROSPECTION_HPP
#define DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PROCESS_INTROSPECTION_HPP

#include "dma_broker/popo/publisher.h"
#include "dma_broker/roudi/introspection_types.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace dma_broker {

class ProcessIntrospection {
public:
    ProcessIntrospection() noexcept = default;
    ~ProcessIntrospection() noexcept;

    ProcessIntrospection(const ProcessIntrospection&) = delete;
    ProcessIntrospection& operator=(const ProcessIntrospection&) = delete;

    void AddProcess(uint32_t runtimeId, int32_t pid, const std::string& runtimeName) noexcept;
    void RemoveProcess(uint32_t runtimeId) noexcept;
    bool AddNode(uint32_t nodeId, const NodeRegistrationRequest& request) noexcept;
    bool RemoveNode(uint32_t runtimeId, uint32_t nodeId) noexcept;
    void RegisterPublisherPort(std::unique_ptr<Publisher> publisher) noexcept;
    void Run() noexcept;
    void Stop() noexcept;
    void SetSendInterval(std::chrono::milliseconds interval) noexcept;
    bool Send() noexcept;
    ProcessIntrospectionFieldTopic Snapshot() const noexcept;

private:
    struct ProcessEntry {
        bool active{false};
        ProcessIntrospectionData data{};
    };
    struct NodeEntry {
        bool active{false};
        uint32_t runtimeId{INVALID_RUNTIME_ID};
        NodeIntrospectionData data{};
    };

    mutable std::mutex dataMutex_;
    std::mutex sendMutex_;
    std::array<ProcessEntry, MAX_RUNTIMES> processes_{};
    std::array<NodeEntry, MAX_NODES> nodes_{};
    std::unique_ptr<Publisher> publisher_;
    std::thread thread_;
    std::atomic<bool> stopRequested_{false};
    std::atomic<uint64_t> sequence_{0U};
    std::chrono::milliseconds sendInterval_{1000};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_INTROSPECTION_PROCESS_INTROSPECTION_HPP
