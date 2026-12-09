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

#include "dma_broker/internal/roudi/introspection/process_introspection.h"

#include <algorithm>
#include <cstring>

namespace dma_broker {

ProcessIntrospection::~ProcessIntrospection() noexcept
{
    Stop();
}

void ProcessIntrospection::AddProcess(uint32_t runtimeId, int32_t pid, const std::string& runtimeName) noexcept
{
    if (runtimeId == 0U || runtimeId == INVALID_RUNTIME_ID || runtimeName.empty() ||
        runtimeName.size() >= PROCESS_NAME_LENGTH) {
        return;
    }

    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& entry : processes_) {
            if (entry.active && entry.data.runtimeId == runtimeId) {
                return;
            }
        }
        for (auto& entry : processes_) {
            if (!entry.active) {
                entry = ProcessEntry{};
                entry.active = true;
                entry.data.runtimeId = runtimeId;
                entry.data.pid = pid;
                (void)AssignFixedString(entry.data.runtimeName, runtimeName);
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
}

void ProcessIntrospection::RemoveProcess(uint32_t runtimeId) noexcept
{
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& node : nodes_) {
            if (node.active && node.runtimeId == runtimeId) {
                node = NodeEntry{};
            }
        }
        for (auto& process : processes_) {
            if (process.active && process.data.runtimeId == runtimeId) {
                process = ProcessEntry{};
                break;
            }
        }
    }
    (void)Send();
}

bool ProcessIntrospection::AddNode(uint32_t nodeId, const NodeRegistrationRequest& request) noexcept
{
    if (nodeId == 0U || nodeId == INVALID_NODE_ID || request.runtimeId == 0U ||
        request.runtimeId == INVALID_RUNTIME_ID || FixedString(request.nodeName).empty() ||
        FixedString(request.nodeNamespace).empty()) {
        return false;
    }

    bool added = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& node : nodes_) {
            if (node.active && node.data.nodeId == nodeId) {
                return false;
            }
        }
        ProcessEntry* process = nullptr;
        for (auto& candidate : processes_) {
            if (candidate.active && candidate.data.runtimeId == request.runtimeId) {
                process = &candidate;
                break;
            }
        }
        if (!process || process->data.nodeCount >= MAX_NODES_PER_RUNTIME) {
            return false;
        }
        for (auto& node : nodes_) {
            if (!node.active) {
                node.active = true;
                node.runtimeId = request.runtimeId;
                node.data.nodeId = nodeId;
                node.data.domainId = request.domainId;
                node.data.deviceIdentifier = request.deviceIdentifier;
                std::memcpy(node.data.nodeName, request.nodeName, sizeof(node.data.nodeName));
                std::memcpy(node.data.nodeNamespace, request.nodeNamespace, sizeof(node.data.nodeNamespace));
                process->data.nodeIds[process->data.nodeCount++] = nodeId;
                added = true;
                break;
            }
        }
    }
    if (added) {
        (void)Send();
    }
    return added;
}

bool ProcessIntrospection::RemoveNode(uint32_t runtimeId, uint32_t nodeId) noexcept
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (auto& node : nodes_) {
            if (node.active && node.runtimeId == runtimeId && node.data.nodeId == nodeId) {
                node = NodeEntry{};
                removed = true;
                break;
            }
        }
        if (!removed) {
            return false;
        }
        for (auto& process : processes_) {
            if (!process.active || process.data.runtimeId != runtimeId) {
                continue;
            }
            for (uint32_t i = 0U; i < process.data.nodeCount; ++i) {
                if (process.data.nodeIds[i] == nodeId) {
                    process.data.nodeIds[i] = process.data.nodeIds[process.data.nodeCount - 1U];
                    process.data.nodeIds[process.data.nodeCount - 1U] = 0U;
                    --process.data.nodeCount;
                    break;
                }
            }
            break;
        }
    }
    (void)Send();
    return true;
}

void ProcessIntrospection::RegisterPublisherPort(std::unique_ptr<Publisher> publisher) noexcept
{
    std::lock_guard<std::mutex> lock(sendMutex_);
    publisher_ = std::move(publisher);
}

void ProcessIntrospection::Run() noexcept
{
    if (thread_.joinable()) {
        return;
    }
    stopRequested_.store(false, std::memory_order_release);
    thread_ = std::thread([this]() {
        while (!stopRequested_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(sendInterval_);
            if (!stopRequested_.load(std::memory_order_acquire)) {
                (void)Send();
            }
        }
    });
}

void ProcessIntrospection::Stop() noexcept
{
    stopRequested_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void ProcessIntrospection::SetSendInterval(std::chrono::milliseconds interval) noexcept
{
    if (interval.count() > 0) {
        sendInterval_ = interval;
    }
}

bool ProcessIntrospection::Send() noexcept
{
    std::lock_guard<std::mutex> sendLock(sendMutex_);
    if (!publisher_ || !publisher_->IsValid()) {
        return false;
    }
    auto data = std::make_unique<ProcessIntrospectionFieldTopic>(Snapshot());
    const ChunkSettings settings{static_cast<uint32_t>(sizeof(*data)), alignof(ProcessIntrospectionFieldTopic)};
    const auto loan = publisher_->LoanChunk(settings);
    if (loan.error != PublisherLoanError::OK || !loan.chunk || !loan.payload.CanCpuAccessDirectly()) {
        return false;
    }
    std::memcpy(loan.payload.payloadAddress, data.get(), sizeof(*data));
    return publisher_->PublishChunk(*loan.chunk, static_cast<uint32_t>(sizeof(*data)),
                                    sequence_.fetch_add(1U, std::memory_order_relaxed));
}

ProcessIntrospectionFieldTopic ProcessIntrospection::Snapshot() const noexcept
{
    ProcessIntrospectionFieldTopic output{};
    std::lock_guard<std::mutex> lock(dataMutex_);
    for (const auto& process : processes_) {
        if (process.active && output.processCount < MAX_RUNTIMES) {
            output.processes[output.processCount++] = process.data;
        }
    }
    for (const auto& node : nodes_) {
        if (node.active && output.nodeCount < MAX_NODES) {
            output.nodes[output.nodeCount++] = node.data;
        }
    }
    return output;
}

} // namespace dma_broker
