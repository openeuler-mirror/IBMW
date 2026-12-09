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

#ifndef DMA_BROKER_INTERNAL_ROUDI_NODE_REGISTRY_HPP
#define DMA_BROKER_INTERNAL_ROUDI_NODE_REGISTRY_HPP

#include "dma_broker/runtime/registration_types.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

namespace dma_broker {

struct NodeRecord {
    uint32_t active{0U};
    uint32_t nodeId{INVALID_NODE_ID};
    NodeRegistrationRequest registration{};
};

class NodeRegistry {
public:
    bool RegisterNode(const NodeRegistrationRequest& request, uint32_t& outNodeId) noexcept;
    bool UnregisterNode(uint32_t runtimeId, uint32_t nodeId) noexcept;
    bool IsOwnedByRuntime(uint32_t nodeId, uint32_t runtimeId) const noexcept;
    bool GetNode(uint32_t nodeId, NodeRecord& outNode) const noexcept;
    uint32_t ReclaimRuntime(uint32_t runtimeId) noexcept;
    uint32_t ActiveNodeCount() const noexcept;
    std::vector<NodeRecord> Snapshot() const;

private:
    uint32_t NextNodeIdLocked() noexcept;

    mutable std::mutex mutex_;
    std::array<NodeRecord, MAX_NODES> nodes_{};
    uint32_t nextNodeId_{1U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_NODE_REGISTRY_HPP
