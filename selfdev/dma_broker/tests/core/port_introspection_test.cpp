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

#include "dma_broker/internal/roudi/introspection/port_introspection.h"
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

#include <cstring>

namespace dma_broker {
namespace {

TEST(PortIntrospection, TracksPublisherAndSubscriberMetadata)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(3U, 9U);
    auto subscriber = registration_test::MakeSubscriberRequest(4U, 10U);
    uint8_t publisherGid[ENDPOINT_GID_LENGTH]{};
    uint8_t subscriberGid[ENDPOINT_GID_LENGTH]{};
    MakeEndpointGid(publisherGid, EndpointKind::PUBLISHER, 3U, 9U, 21U, 7U);
    MakeEndpointGid(subscriberGid, EndpointKind::SUBSCRIBER, 4U, 10U, 22U, 7U);

    ASSERT_TRUE(introspection.AddPublisher(7U, 21U, publisher, publisherGid));
    ASSERT_TRUE(introspection.AddSubscriber(7U, 22U, subscriber, subscriberGid));
    const auto snapshot = introspection.Snapshot();

    ASSERT_EQ(snapshot.publisherCount, 1U);
    ASSERT_EQ(snapshot.subscriberCount, 1U);
    EXPECT_EQ(snapshot.publishers[0].publisherId, 21U);
    EXPECT_EQ(snapshot.publishers[0].common.runtimeId, 3U);
    EXPECT_EQ(snapshot.publishers[0].common.nodeId, 9U);
    EXPECT_EQ(snapshot.publishers[0].common.domainId, 7U);
    EXPECT_EQ(snapshot.publishers[0].options.historyCapacity, 0U);
    EXPECT_EQ(snapshot.publishers[0].common.qos.depth, 8U);
    EXPECT_EQ(std::memcmp(snapshot.publishers[0].common.endpointGid, publisherGid, ENDPOINT_GID_LENGTH), 0);
    EXPECT_EQ(snapshot.subscribers[0].subscriberId, 22U);
    EXPECT_EQ(snapshot.subscribers[0].options.queueCapacity, 32U);
    EXPECT_EQ(snapshot.subscribers[0].common.qos.depth, 32U);
    EXPECT_EQ(std::memcmp(snapshot.subscribers[0].common.endpointGid, subscriberGid, ENDPOINT_GID_LENGTH), 0);
    EXPECT_TRUE(introspection.HasEndpointsForNode(9U));
    EXPECT_TRUE(introspection.HasEndpointsForNode(10U));
}

TEST(PortIntrospection, RejectsMissingServiceFieldsAndInvalidEndpointIdentity)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(3U, 9U);
    uint8_t gid[ENDPOINT_GID_LENGTH]{};

    auto missingType = publisher.service;
    missingType.service[0] = '\0';
    EXPECT_FALSE(introspection.CanRegister(7U, missingType));
    publisher.service = missingType;
    EXPECT_FALSE(introspection.AddPublisher(7U, 21U, publisher, gid));

    publisher = registration_test::MakePublisherRequest(INVALID_RUNTIME_ID, 9U);
    EXPECT_FALSE(introspection.AddPublisher(7U, 21U, publisher, gid));
    publisher = registration_test::MakePublisherRequest(3U, INVALID_NODE_ID);
    EXPECT_FALSE(introspection.AddPublisher(7U, 21U, publisher, gid));
    publisher = registration_test::MakePublisherRequest(3U, 9U);
    EXPECT_FALSE(introspection.AddPublisher(7U, INVALID_PUBLISHER_ID, publisher, gid));
    EXPECT_EQ(introspection.Snapshot().publisherCount, 0U);
}

TEST(PortIntrospection, RejectsTypeAndKnownClassHashConflictsOnlyWithinDomainAndTopic)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(3U, 9U);
    registration_test::SetClassHash(publisher.service, 100U);
    uint8_t publisherGid[ENDPOINT_GID_LENGTH]{};
    ASSERT_TRUE(introspection.AddPublisher(7U, 21U, publisher, publisherGid));

    auto differentType = registration_test::MakeSubscriberRequest(4U, 10U, "dma_broker_msgs/msg/DepthFrame1280x720");
    EXPECT_FALSE(introspection.CanRegister(7U, differentType.service));
    EXPECT_TRUE(introspection.CanRegister(8U, differentType.service));

    auto differentTopic =
        registration_test::MakeSubscriberRequest(4U, 10U, "dma_broker_msgs/msg/DepthFrame1280x720", "/camera/rear");
    EXPECT_TRUE(introspection.CanRegister(7U, differentTopic.service));

    auto unknownHash = registration_test::MakeSubscriberRequest(4U, 10U);
    EXPECT_TRUE(introspection.CanRegister(7U, unknownHash.service));

    auto conflictingHash = registration_test::MakeSubscriberRequest(4U, 10U);
    registration_test::SetClassHash(conflictingHash.service, 200U);
    EXPECT_FALSE(introspection.CanRegister(7U, conflictingHash.service));
}

TEST(PortIntrospection, RejectsDuplicateEndpointIdsAndHonorsRuntimeOwnershipOnRemoval)
{
    PortIntrospection introspection;
    auto first = registration_test::MakePublisherRequest(3U, 9U);
    auto duplicate = registration_test::MakePublisherRequest(4U, 10U, first.service.service, "/camera/rear");
    uint8_t firstGid[ENDPOINT_GID_LENGTH]{};
    uint8_t duplicateGid[ENDPOINT_GID_LENGTH]{};
    ASSERT_TRUE(introspection.AddPublisher(7U, 21U, first, firstGid));
    EXPECT_FALSE(introspection.AddPublisher(7U, 21U, duplicate, duplicateGid));

    EXPECT_FALSE(introspection.RemovePublisher(4U, 21U));
    EXPECT_TRUE(introspection.HasEndpointsForNode(9U));
    EXPECT_TRUE(introspection.RemovePublisher(3U, 21U));
    EXPECT_FALSE(introspection.HasEndpointsForNode(9U));
    EXPECT_FALSE(introspection.RemovePublisher(3U, 21U));
}

TEST(PortIntrospection, RejectsUnsupportedHistoryAndQueueCapacity)
{
    PortIntrospection introspection;
    uint8_t gid[ENDPOINT_GID_LENGTH]{};

    auto publisher = registration_test::MakePublisherRequest(3U, 9U);
    publisher.options.historyCapacity = 1U;
    EXPECT_FALSE(introspection.AddPublisher(7U, 21U, publisher, gid));

    auto subscriber = registration_test::MakeSubscriberRequest(4U, 10U);
    subscriber.options.queueCapacity = 0U;
    EXPECT_FALSE(introspection.AddSubscriber(7U, 22U, subscriber, gid));
    subscriber.options.queueCapacity = SUBSCRIBER_QUEUE_CAPACITY + 1U;
    EXPECT_FALSE(introspection.AddSubscriber(7U, 22U, subscriber, gid));
}

TEST(PortIntrospection, RemovesAllEndpointsOwnedByRuntime)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(3U, 9U);
    auto subscriber = registration_test::MakeSubscriberRequest(3U, 9U);
    auto other = registration_test::MakeSubscriberRequest(4U, 10U, subscriber.service.service, "/camera/rear");
    uint8_t gid[ENDPOINT_GID_LENGTH]{};
    ASSERT_TRUE(introspection.AddPublisher(7U, 21U, publisher, gid));
    ASSERT_TRUE(introspection.AddSubscriber(7U, 22U, subscriber, gid));
    ASSERT_TRUE(introspection.AddSubscriber(7U, 23U, other, gid));

    EXPECT_EQ(introspection.RemoveRuntime(3U), 2U);
    const auto snapshot = introspection.Snapshot();
    EXPECT_EQ(snapshot.publisherCount, 0U);
    ASSERT_EQ(snapshot.subscriberCount, 1U);
    EXPECT_EQ(snapshot.subscribers[0].subscriberId, 23U);
    EXPECT_EQ(introspection.RemoveRuntime(99U), 0U);
}

TEST(PortIntrospection, OmitsBrokerInternalPublishersAndSubscribers)
{
    PortIntrospection introspection;
    auto publisher = registration_test::MakePublisherRequest(1U, 2U);
    auto subscriber = registration_test::MakeSubscriberRequest(1U, 2U);
    publisher.service = IntrospectionServiceDescription(PROCESS_INTROSPECTION_EVENT);
    subscriber.service = IntrospectionServiceDescription(PORT_INTROSPECTION_EVENT);
    uint8_t gid[ENDPOINT_GID_LENGTH]{};

    EXPECT_TRUE(introspection.AddPublisher(0U, 3U, publisher, gid));
    EXPECT_TRUE(introspection.AddSubscriber(0U, 4U, subscriber, gid));
    const auto snapshot = introspection.Snapshot();
    EXPECT_EQ(snapshot.publisherCount, 0U);
    EXPECT_EQ(snapshot.subscriberCount, 0U);
}

TEST(PortIntrospection, SendWithoutInternalPublisherFailsCleanly)
{
    PortIntrospection introspection;
    EXPECT_FALSE(introspection.Send());
    introspection.ReportMessage();
}

} // namespace
} // namespace dma_broker
