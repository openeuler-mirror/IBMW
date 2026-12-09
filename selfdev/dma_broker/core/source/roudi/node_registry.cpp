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

#include "dma_broker/internal/roudi/node_registry.h"

namespace dma_broker {

bool NodeRegistry::RegisterNode(const NodeRegistrationRequest& request, uint32_t& outNodeId) noexcept
{
    outNodeId = INVALID_NODE_ID;
    if (request.runtimeId == INVALID_RUNTIME_ID || request.runtimeId == 0U || FixedString(request.nodeName).empty() ||
        FixedString(request.nodeNamespace).empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t runtimeNodeCount = 0U;
    for (const auto& node : nodes_) {
        if (node.active != 0U && node.registration.runtimeId == request.runtimeId) {
            ++runtimeNodeCount;
        }
    }
    if (runtimeNodeCount >= MAX_NODES_PER_RUNTIME) {
        return false;
    }

    for (auto& node : nodes_) {
        if (node.active == 0U) {
            const uint32_t nodeId = NextNodeIdLocked();
            if (nodeId == INVALID_NODE_ID) {
                return false;
            }
            node.active = 1U;
            node.nodeId = nodeId;
            node.registration = request;
            outNodeId = nodeId;
            return true;
        }
    }
    return false;
}

bool NodeRegistry::UnregisterNode(uint32_t runtimeId, uint32_t nodeId) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& node : nodes_) {
        if (node.active != 0U && node.nodeId == nodeId && node.registration.runtimeId == runtimeId) {
            node = NodeRecord{};
            return true;
        }
    }
    return false;
}

bool NodeRegistry::IsOwnedByRuntime(uint32_t nodeId, uint32_t runtimeId) const noexcept
{
    NodeRecord node{};
    return GetNode(nodeId, node) && node.registration.runtimeId == runtimeId;
}

bool NodeRegistry::GetNode(uint32_t nodeId, NodeRecord& outNode) const noexcept
{
    if (nodeId == INVALID_NODE_ID || nodeId == 0U) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& node : nodes_) {
        if (node.active != 0U && node.nodeId == nodeId) {
            outNode = node;
            return true;
        }
    }
    return false;
}

uint32_t NodeRegistry::ReclaimRuntime(uint32_t runtimeId) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t reclaimed = 0U;
    for (auto& node : nodes_) {
        if (node.active != 0U && node.registration.runtimeId == runtimeId) {
            node = NodeRecord{};
            ++reclaimed;
        }
    }
    return reclaimed;
}

uint32_t NodeRegistry::ActiveNodeCount() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t count = 0U;
    for (const auto& node : nodes_) {
        count += node.active != 0U ? 1U : 0U;
    }
    return count;
}

std::vector<NodeRecord> NodeRegistry::Snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<NodeRecord> result;
    result.reserve(MAX_NODES);
    for (const auto& node : nodes_) {
        if (node.active != 0U) {
            result.push_back(node);
        }
    }
    return result;
}

uint32_t NodeRegistry::NextNodeIdLocked() noexcept
{
    for (uint32_t attempt = 0U; attempt < MAX_NODES + 1U; ++attempt) {
        uint32_t candidate = nextNodeId_++;
        if (nextNodeId_ == 0U || nextNodeId_ == INVALID_NODE_ID) {
            nextNodeId_ = 1U;
        }
        if (candidate == 0U || candidate == INVALID_NODE_ID) {
            continue;
        }
        bool used = false;
        for (const auto& node : nodes_) {
            if (node.active != 0U && node.nodeId == candidate) {
                used = true;
                break;
            }
        }
        if (!used) {
            return candidate;
        }
    }
    return INVALID_NODE_ID;
}

} // namespace dma_broker
