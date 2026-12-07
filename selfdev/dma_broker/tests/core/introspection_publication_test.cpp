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

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/introspection/port_introspection.h"
#include "dma_broker/internal/roudi/introspection/process_introspection.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "dma_broker/popo/publisher.h"
#include "dma_broker/popo/subscriber.h"
#include "registration_test_helpers.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

namespace dma_broker {
namespace {

struct IntrospectionEndpoints {
    std::unique_ptr<Publisher> publisher;
    std::unique_ptr<Subscriber> subscriber;
};

class IntrospectionPublicationTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        mShmName = test::UniqueShmName("dma_broker_introspection");

        BrokerConfig config;
        config.broker.defaultMaxHeldPerSubscriber = 4U;
        PoolSpec pool;
        pool.name = "introspection";
        pool.kind = PayloadPoolKind::GENERAL;
        pool.kindSet = true;
        pool.chunkSize = static_cast<uint32_t>(
            std::max(sizeof(ProcessIntrospectionFieldTopic), sizeof(PortIntrospectionFieldTopic)));
        pool.chunkCount = 4U;
        config.pools.push_back(pool);

        mMemory = std::make_unique<MemoryManager>(mShmName, config);
        ASSERT_TRUE(mMemory->IsValid()) << mMemory->Error();
        mPorts = std::make_unique<PortRegistry>(*mMemory);
    }

    void TearDown() override
    {
        mPorts.reset();
        mMemory.reset();
        test::CleanupShm(mShmName);
    }

    IntrospectionEndpoints CreateEndpoints(const std::string& topic)
    {
        constexpr uint32_t subscriberRuntimeId = 901U;
        constexpr uint32_t publisherRuntimeId = 902U;

        uint32_t subscriberId = 0U;
        uint32_t subscriberSlot = INVALID_SUBSCRIBER_SLOT;
        if (!mPorts->RegisterSubscriber(subscriberRuntimeId, topic, subscriberId, subscriberSlot)) {
            return {};
        }

        uint32_t publisherId = INVALID_PUBLISHER_ID;
        uint32_t publisherSlot = INVALID_PUBLISHER_SLOT;
        uint32_t topicId = 0U;
        PayloadPoolKind allocationKind = PayloadPoolKind::GENERAL;
        uint32_t maxPayloadSize = 0U;
        if (!mPorts->RegisterPublisher(publisherRuntimeId, topic, "introspection-test", publisherId, publisherSlot,
                                       topicId, allocationKind, maxPayloadSize)) {
            return {};
        }

        RegistrationResult subscriberRegistration{};
        subscriberRegistration.runtimeId = subscriberRuntimeId;
        subscriberRegistration.id = subscriberId;
        subscriberRegistration.subscriberId = subscriberId;
        subscriberRegistration.subscriberSlot = subscriberSlot;
        subscriberRegistration.topicId = topicId;
        subscriberRegistration.shmName = mShmName;

        RegistrationResult publisherRegistration{};
        publisherRegistration.runtimeId = publisherRuntimeId;
        publisherRegistration.id = topicId;
        publisherRegistration.topicId = topicId;
        publisherRegistration.publisherId = publisherId;
        publisherRegistration.publisherSlot = publisherSlot;
        publisherRegistration.allocationKind = allocationKind;
        publisherRegistration.maxPayloadSize = maxPayloadSize;
        publisherRegistration.shmName = mShmName;

        IntrospectionEndpoints endpoints;
        endpoints.subscriber = std::make_unique<Subscriber>(subscriberRegistration);
        endpoints.publisher = std::make_unique<Publisher>(publisherRegistration, topic);
        return endpoints;
    }

    std::string mShmName;
    std::unique_ptr<MemoryManager> mMemory;
    std::unique_ptr<PortRegistry> mPorts;
};

TEST_F(IntrospectionPublicationTest, ProcessSnapshotTravelsThroughInternalFieldTopic)
{
    ProcessIntrospection introspection;
    introspection.AddProcess(12U, 3456, "late_join_runtime");
    ASSERT_TRUE(introspection.AddNode(34U, registration_test::MakeNodeRequest(12U, "late_join_node", "/sensorhub")));

    auto endpoints = CreateEndpoints(PROCESS_INTROSPECTION_TOPIC);
    ASSERT_NE(endpoints.publisher, nullptr);
    ASSERT_NE(endpoints.subscriber, nullptr);
    ASSERT_TRUE(endpoints.publisher->IsValid()) << endpoints.publisher->Error();
    ASSERT_TRUE(endpoints.subscriber->IsValid()) << endpoints.subscriber->Error();
    introspection.RegisterPublisherPort(std::move(endpoints.publisher));

    ASSERT_TRUE(introspection.Send());
    const auto take = endpoints.subscriber->Take();
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    const auto* header = endpoints.subscriber->Header(take.ref);
    const auto* payload = endpoints.subscriber->Payload(take.ref);
    ASSERT_NE(header, nullptr);
    ASSERT_NE(payload, nullptr);
    EXPECT_EQ(header->payloadSize, sizeof(ProcessIntrospectionFieldTopic));
    EXPECT_EQ(header->sequence, 0U);

    const auto* snapshot = reinterpret_cast<const ProcessIntrospectionFieldTopic*>(payload);
    ASSERT_EQ(snapshot->processCount, 1U);
    ASSERT_EQ(snapshot->nodeCount, 1U);
    EXPECT_EQ(snapshot->processes[0].runtimeId, 12U);
    EXPECT_EQ(snapshot->processes[0].nodeIds[0], 34U);
    EXPECT_EQ(snapshot->nodes[0].nodeId, 34U);
    EXPECT_EQ(FixedString(snapshot->nodes[0].nodeName), "late_join_node");
    EXPECT_TRUE(endpoints.subscriber->Release(take.ref));

    ASSERT_TRUE(introspection.Send());
    const auto secondTake = endpoints.subscriber->Take();
    ASSERT_EQ(secondTake.error, SubscriberTakeError::OK);
    ASSERT_NE(endpoints.subscriber->Header(secondTake.ref), nullptr);
    EXPECT_EQ(endpoints.subscriber->Header(secondTake.ref)->sequence, 1U);
    EXPECT_TRUE(endpoints.subscriber->Release(secondTake.ref));
}

TEST_F(IntrospectionPublicationTest, PortSnapshotTravelsThroughInternalFieldTopic)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(31U, 41U);
    uint8_t gid[ENDPOINT_GID_LENGTH]{};
    MakeEndpointGid(gid, EndpointKind::PUBLISHER, 31U, 41U, 51U, 7U);
    ASSERT_TRUE(introspection.AddPublisher(7U, 51U, publisher, gid));

    auto endpoints = CreateEndpoints(PORT_INTROSPECTION_TOPIC);
    ASSERT_NE(endpoints.publisher, nullptr);
    ASSERT_NE(endpoints.subscriber, nullptr);
    ASSERT_TRUE(endpoints.publisher->IsValid()) << endpoints.publisher->Error();
    ASSERT_TRUE(endpoints.subscriber->IsValid()) << endpoints.subscriber->Error();
    introspection.RegisterPublisherPort(std::move(endpoints.publisher));

    ASSERT_TRUE(introspection.Send());
    const auto take = endpoints.subscriber->Take();
    ASSERT_EQ(take.error, SubscriberTakeError::OK);
    const auto* header = endpoints.subscriber->Header(take.ref);
    const auto* payload = endpoints.subscriber->Payload(take.ref);
    ASSERT_NE(header, nullptr);
    ASSERT_NE(payload, nullptr);
    EXPECT_EQ(header->payloadSize, sizeof(PortIntrospectionFieldTopic));
    EXPECT_EQ(header->sequence, 0U);

    const auto* snapshot = reinterpret_cast<const PortIntrospectionFieldTopic*>(payload);
    ASSERT_EQ(snapshot->publisherCount, 1U);
    EXPECT_EQ(snapshot->publishers[0].publisherId, 51U);
    EXPECT_EQ(snapshot->publishers[0].common.runtimeId, 31U);
    EXPECT_EQ(FixedString(snapshot->publishers[0].common.service.instance), "/camera/front");
    EXPECT_EQ(std::memcmp(snapshot->publishers[0].common.endpointGid, gid, ENDPOINT_GID_LENGTH), 0);
    EXPECT_TRUE(endpoints.subscriber->Release(take.ref));
}

} // namespace
} // namespace dma_broker
