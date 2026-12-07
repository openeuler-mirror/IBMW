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
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

#include <set>

namespace dma_broker {
namespace {

TEST(NodeRegistry, RegistersLooksUpAndUnregistersOnlyForOwner)
{
    NodeRegistry registry;
    uint32_t nodeId = INVALID_NODE_ID;
    const auto request = registration_test::MakeNodeRequest(3U);

    ASSERT_TRUE(registry.RegisterNode(request, nodeId));
    EXPECT_NE(nodeId, 0U);
    EXPECT_NE(nodeId, INVALID_NODE_ID);
    EXPECT_TRUE(registry.IsOwnedByRuntime(nodeId, 3U));
    EXPECT_FALSE(registry.IsOwnedByRuntime(nodeId, 4U));

    NodeRecord record{};
    ASSERT_TRUE(registry.GetNode(nodeId, record));
    EXPECT_EQ(record.nodeId, nodeId);
    EXPECT_EQ(record.registration.domainId, 7U);
    EXPECT_EQ(FixedString(record.registration.nodeName), "camera_node");
    EXPECT_FALSE(registry.UnregisterNode(4U, nodeId));
    EXPECT_TRUE(registry.UnregisterNode(3U, nodeId));
    EXPECT_FALSE(registry.GetNode(nodeId, record));
}

TEST(NodeRegistry, RejectsInvalidRegistrationRequests)
{
    NodeRegistry registry;
    uint32_t nodeId = INVALID_NODE_ID;

    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(0U), nodeId));
    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(INVALID_RUNTIME_ID), nodeId));
    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(1U, "", "/sensorhub"), nodeId));
    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(1U, "node", ""), nodeId));
    EXPECT_EQ(registry.ActiveNodeCount(), 0U);
}

TEST(NodeRegistry, RuntimeReclaimOnlyRemovesOwnedNodes)
{
    NodeRegistry registry;
    uint32_t first = INVALID_NODE_ID;
    uint32_t second = INVALID_NODE_ID;
    uint32_t other = INVALID_NODE_ID;
    ASSERT_TRUE(registry.RegisterNode(registration_test::MakeNodeRequest(3U, "first"), first));
    ASSERT_TRUE(registry.RegisterNode(registration_test::MakeNodeRequest(3U, "second"), second));
    ASSERT_TRUE(registry.RegisterNode(registration_test::MakeNodeRequest(4U, "other"), other));

    EXPECT_EQ(registry.ReclaimRuntime(3U), 2U);
    EXPECT_FALSE(registry.IsOwnedByRuntime(first, 3U));
    EXPECT_FALSE(registry.IsOwnedByRuntime(second, 3U));
    EXPECT_TRUE(registry.IsOwnedByRuntime(other, 4U));
    ASSERT_EQ(registry.Snapshot().size(), 1U);
    EXPECT_EQ(registry.Snapshot()[0].nodeId, other);
}

TEST(NodeRegistry, ReportsCapacityAndGeneratesUniqueIds)
{
    NodeRegistry registry;
    std::set<uint32_t> ids;
    for (uint32_t index = 0U; index < MAX_NODES; ++index) {
        uint32_t nodeId = INVALID_NODE_ID;
        const uint32_t runtimeId = 1U + index / MAX_NODES_PER_RUNTIME;
        ASSERT_TRUE(registry.RegisterNode(registration_test::MakeNodeRequest(runtimeId), nodeId));
        EXPECT_TRUE(ids.insert(nodeId).second);
    }

    uint32_t extra = INVALID_NODE_ID;
    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(1U, "extra"), extra));
    EXPECT_EQ(registry.ActiveNodeCount(), MAX_NODES);
}

TEST(NodeRegistry, RejectsMoreThanMaximumNodesForOneRuntime)
{
    NodeRegistry registry;
    for (uint32_t index = 0U; index < MAX_NODES_PER_RUNTIME; ++index) {
        uint32_t nodeId = INVALID_NODE_ID;
        ASSERT_TRUE(registry.RegisterNode(registration_test::MakeNodeRequest(9U), nodeId));
    }

    uint32_t extra = 123U;
    EXPECT_FALSE(registry.RegisterNode(registration_test::MakeNodeRequest(9U, "extra"), extra));
    EXPECT_EQ(extra, INVALID_NODE_ID);
}

} // namespace
} // namespace dma_broker
