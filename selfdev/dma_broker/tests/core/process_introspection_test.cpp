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
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

namespace dma_broker {
namespace {

TEST(ProcessIntrospection, BuildsAndUpdatesProcessAndNodeSnapshot)
{
    ProcessIntrospection introspection;
    introspection.AddProcess(3U, 1234, "camera_runtime");
    ASSERT_TRUE(introspection.AddNode(9U, registration_test::MakeNodeRequest(3U)));

    auto snapshot = introspection.Snapshot();
    ASSERT_EQ(snapshot.processCount, 1U);
    ASSERT_EQ(snapshot.nodeCount, 1U);
    EXPECT_EQ(snapshot.processes[0].runtimeId, 3U);
    EXPECT_EQ(snapshot.processes[0].pid, 1234);
    EXPECT_EQ(FixedString(snapshot.processes[0].runtimeName), "camera_runtime");
    ASSERT_EQ(snapshot.processes[0].nodeCount, 1U);
    EXPECT_EQ(snapshot.processes[0].nodeIds[0], 9U);
    EXPECT_EQ(snapshot.nodes[0].nodeId, 9U);
    EXPECT_EQ(snapshot.nodes[0].domainId, 7U);
    EXPECT_EQ(FixedString(snapshot.nodes[0].nodeName), "camera_node");

    EXPECT_FALSE(introspection.RemoveNode(4U, 9U));
    EXPECT_TRUE(introspection.RemoveNode(3U, 9U));
    snapshot = introspection.Snapshot();
    EXPECT_EQ(snapshot.nodeCount, 0U);
    EXPECT_EQ(snapshot.processes[0].nodeCount, 0U);
}

TEST(ProcessIntrospection, NodeRequiresKnownProcessAndUniqueValidNodeId)
{
    ProcessIntrospection introspection;
    const auto request = registration_test::MakeNodeRequest(3U);

    EXPECT_FALSE(introspection.AddNode(9U, request));
    introspection.AddProcess(3U, 1234, "camera_runtime");
    EXPECT_FALSE(introspection.AddNode(0U, request));
    EXPECT_FALSE(introspection.AddNode(INVALID_NODE_ID, request));
    ASSERT_TRUE(introspection.AddNode(9U, request));
    EXPECT_FALSE(introspection.AddNode(9U, request));
    EXPECT_EQ(introspection.Snapshot().nodeCount, 1U);
}

TEST(ProcessIntrospection, ReaddingProcessAfterTableHoleDoesNotCreateDuplicate)
{
    ProcessIntrospection introspection;
    introspection.AddProcess(1U, 1001, "first");
    introspection.AddProcess(2U, 1002, "second");
    introspection.RemoveProcess(1U);
    introspection.AddProcess(2U, 2002, "duplicate");

    const auto snapshot = introspection.Snapshot();
    ASSERT_EQ(snapshot.processCount, 1U);
    EXPECT_EQ(snapshot.processes[0].runtimeId, 2U);
    EXPECT_EQ(snapshot.processes[0].pid, 1002);
    EXPECT_EQ(FixedString(snapshot.processes[0].runtimeName), "second");
}

TEST(ProcessIntrospection, RemovingProcessAlsoRemovesItsNodes)
{
    ProcessIntrospection introspection;
    introspection.AddProcess(1U, 1001, "first");
    introspection.AddProcess(2U, 1002, "second");
    ASSERT_TRUE(introspection.AddNode(10U, registration_test::MakeNodeRequest(1U, "first_node")));
    ASSERT_TRUE(introspection.AddNode(20U, registration_test::MakeNodeRequest(2U, "second_node")));

    introspection.RemoveProcess(1U);
    const auto snapshot = introspection.Snapshot();
    ASSERT_EQ(snapshot.processCount, 1U);
    ASSERT_EQ(snapshot.nodeCount, 1U);
    EXPECT_EQ(snapshot.processes[0].runtimeId, 2U);
    EXPECT_EQ(snapshot.nodes[0].nodeId, 20U);
}

TEST(ProcessIntrospection, RejectsInvalidProcessesAndEnforcesPerRuntimeNodeLimit)
{
    ProcessIntrospection introspection;
    introspection.AddProcess(0U, 1, "invalid_zero");
    introspection.AddProcess(INVALID_RUNTIME_ID, 2, "invalid_max");
    introspection.AddProcess(1U, 3, "");
    EXPECT_EQ(introspection.Snapshot().processCount, 0U);

    introspection.AddProcess(1U, 1001, "runtime");
    for (uint32_t index = 0U; index < MAX_NODES_PER_RUNTIME; ++index) {
        ASSERT_TRUE(introspection.AddNode(index + 1U, registration_test::MakeNodeRequest(1U)));
    }
    EXPECT_FALSE(introspection.AddNode(MAX_NODES_PER_RUNTIME + 1U, registration_test::MakeNodeRequest(1U)));
    const auto snapshot = introspection.Snapshot();
    ASSERT_EQ(snapshot.processCount, 1U);
    EXPECT_EQ(snapshot.processes[0].nodeCount, MAX_NODES_PER_RUNTIME);
    EXPECT_EQ(snapshot.nodeCount, MAX_NODES_PER_RUNTIME);
}

} // namespace
} // namespace dma_broker
