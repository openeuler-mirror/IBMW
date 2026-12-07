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

#include "dma_broker/internal/ipc/registration_serialization.h"
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

#include <sstream>
#include <string>

namespace dma_broker {
namespace {

void ExpectQosEqual(const QosProfile& actual, const QosProfile& expected)
{
    EXPECT_EQ(actual.history, expected.history);
    EXPECT_EQ(actual.reliability, expected.reliability);
    EXPECT_EQ(actual.durability, expected.durability);
    EXPECT_EQ(actual.liveliness, expected.liveliness);
    EXPECT_EQ(actual.avoidRosNamespaceConventions, expected.avoidRosNamespaceConventions);
    EXPECT_EQ(actual.depth, expected.depth);
    EXPECT_EQ(actual.deadline.sec, expected.deadline.sec);
    EXPECT_EQ(actual.deadline.nsec, expected.deadline.nsec);
    EXPECT_EQ(actual.lifespan.sec, expected.lifespan.sec);
    EXPECT_EQ(actual.lifespan.nsec, expected.lifespan.nsec);
    EXPECT_EQ(actual.livelinessLeaseDuration.sec, expected.livelinessLeaseDuration.sec);
    EXPECT_EQ(actual.livelinessLeaseDuration.nsec, expected.livelinessLeaseDuration.nsec);
}

TEST(RegistrationSerialization, RoundTripsNodeRequest)
{
    const auto request = registration_test::MakeNodeRequest(11U, "front_camera", "/robot/sensorhub", 23U, 987U);
    NodeRegistrationRequest decoded{};
    std::istringstream input{SerializeNodeRegistrationRequest(request)};

    ASSERT_TRUE(DeserializeNodeRegistrationRequest(input, decoded));
    EXPECT_EQ(decoded.runtimeId, 11U);
    EXPECT_EQ(decoded.domainId, 23U);
    EXPECT_EQ(decoded.deviceIdentifier, 987U);
    EXPECT_EQ(FixedString(decoded.nodeName), "front_camera");
    EXPECT_EQ(FixedString(decoded.nodeNamespace), "/robot/sensorhub");
}

TEST(RegistrationSerialization, RoundTripsPublisherRequestIncludingOptionsAndQos)
{
    auto request = registration_test::MakePublisherRequest(11U, 19U);
    registration_test::SetClassHash(request.service, 100U);
    PublisherRegistrationRequest decoded{};
    std::istringstream input{SerializePublisherRegistrationRequest(request)};

    ASSERT_TRUE(DeserializePublisherRegistrationRequest(input, decoded));
    EXPECT_EQ(decoded.runtimeId, request.runtimeId);
    EXPECT_EQ(decoded.nodeId, request.nodeId);
    EXPECT_EQ(FixedString(decoded.service.service), FixedString(request.service.service));
    EXPECT_EQ(FixedString(decoded.service.instance), FixedString(request.service.instance));
    EXPECT_EQ(FixedString(decoded.service.event), FixedString(request.service.event));
    EXPECT_EQ(decoded.service.interfaceSource, request.service.interfaceSource);
    for (uint32_t index = 0U; index < 4U; ++index) {
        EXPECT_EQ(decoded.service.classHash[index], request.service.classHash[index]);
    }
    EXPECT_EQ(decoded.options.historyCapacity, request.options.historyCapacity);
    EXPECT_EQ(decoded.options.offerOnCreate, request.options.offerOnCreate);
    ExpectQosEqual(decoded.qos, request.qos);
}

TEST(RegistrationSerialization, RoundTripsSubscriberRequestIncludingOptionsAndQos)
{
    auto request = registration_test::MakeSubscriberRequest(12U, 20U);
    registration_test::SetClassHash(request.service, 200U);
    SubscriberRegistrationRequest decoded{};
    std::istringstream input{SerializeSubscriberRegistrationRequest(request)};

    ASSERT_TRUE(DeserializeSubscriberRegistrationRequest(input, decoded));
    EXPECT_EQ(decoded.runtimeId, request.runtimeId);
    EXPECT_EQ(decoded.nodeId, request.nodeId);
    EXPECT_EQ(FixedString(decoded.service.service), FixedString(request.service.service));
    EXPECT_EQ(FixedString(decoded.service.instance), FixedString(request.service.instance));
    EXPECT_EQ(FixedString(decoded.service.event), FixedString(request.service.event));
    EXPECT_EQ(decoded.service.interfaceSource, request.service.interfaceSource);
    EXPECT_EQ(decoded.options.queueCapacity, request.options.queueCapacity);
    EXPECT_EQ(decoded.options.subscribeOnCreate, request.options.subscribeOnCreate);
    ExpectQosEqual(decoded.qos, request.qos);
}

TEST(RegistrationSerialization, RoundTripsClientRequest)
{
    auto request = registration_test::MakeClientRequest(21U, 31U);
    registration_test::SetClassHash(request.service, 300U);
    ClientRegistrationRequest decoded{};
    std::istringstream input{SerializeClientRegistrationRequest(request)};

    ASSERT_TRUE(DeserializeClientRegistrationRequest(input, decoded));
    EXPECT_EQ(decoded.runtimeId, request.runtimeId);
    EXPECT_EQ(decoded.nodeId, request.nodeId);
    EXPECT_EQ(FixedString(decoded.service.service), "example_interfaces/srv/AddTwoInts");
    EXPECT_EQ(FixedString(decoded.service.instance), "/calculator/add");
    EXPECT_EQ(FixedString(decoded.service.event), "rpc");
    EXPECT_EQ(decoded.options.responseQueueCapacity, 16U);
    EXPECT_EQ(decoded.options.connectOnCreate, 1U);
    EXPECT_EQ(decoded.service.classHash[3], 303U);
}

TEST(RegistrationSerialization, RoundTripsServerRequest)
{
    auto request = registration_test::MakeServerRequest(22U, 32U);
    registration_test::SetClassHash(request.service, 400U);
    ServerRegistrationRequest decoded{};
    std::istringstream input{SerializeServerRegistrationRequest(request)};

    ASSERT_TRUE(DeserializeServerRegistrationRequest(input, decoded));
    EXPECT_EQ(decoded.runtimeId, request.runtimeId);
    EXPECT_EQ(decoded.nodeId, request.nodeId);
    EXPECT_EQ(FixedString(decoded.service.service), "example_interfaces/srv/AddTwoInts");
    EXPECT_EQ(FixedString(decoded.service.instance), "/calculator/add");
    EXPECT_EQ(FixedString(decoded.service.event), "rpc");
    EXPECT_EQ(decoded.options.requestQueueCapacity, 24U);
    EXPECT_EQ(decoded.options.offerOnCreate, 1U);
    EXPECT_EQ(decoded.service.classHash[0], 400U);
}

TEST(RegistrationSerialization, RejectsTruncatedAndOversizedNodeRequests)
{
    NodeRegistrationRequest decoded{};
    std::istringstream truncated{"1 7 42 \"node_without_namespace\""};
    EXPECT_FALSE(DeserializeNodeRegistrationRequest(truncated, decoded));

    const std::string oversizedName(ROS_NODE_NAME_LENGTH, 'n');
    std::istringstream oversized{"1 7 42 \"" + oversizedName + "\" \"/sensorhub\""};
    EXPECT_FALSE(DeserializeNodeRegistrationRequest(oversized, decoded));
}

TEST(RegistrationSerialization, RejectsInvalidBooleanAndQosByteValues)
{
    auto publisher = registration_test::MakePublisherRequest(11U, 19U);
    publisher.options.historyCapacity = 987654321U;
    auto publisherText = SerializePublisherRegistrationRequest(publisher);
    const auto publisherOptions = publisherText.find(" 987654321 1 ");
    ASSERT_NE(publisherOptions, std::string::npos);
    publisherText.replace(publisherOptions, 13U, " 987654321 2 ");
    PublisherRegistrationRequest decodedPublisher{};
    std::istringstream publisherInput{publisherText};
    EXPECT_FALSE(DeserializePublisherRegistrationRequest(publisherInput, decodedPublisher));

    auto subscriber = registration_test::MakeSubscriberRequest(12U, 20U);
    auto subscriberText = SerializeSubscriberRegistrationRequest(subscriber);
    const auto qosBytes = subscriberText.find(" 1 2 3 4 1 32 ");
    ASSERT_NE(qosBytes, std::string::npos);
    subscriberText.replace(qosBytes, 2U, " 256");
    SubscriberRegistrationRequest decodedSubscriber{};
    std::istringstream subscriberInput{subscriberText};
    EXPECT_FALSE(DeserializeSubscriberRegistrationRequest(subscriberInput, decodedSubscriber));
}

TEST(RegistrationSerialization, RejectsUnexpectedTrailingFields)
{
    const auto request = registration_test::MakeSubscriberRequest(12U, 20U);
    SubscriberRegistrationRequest decoded{};
    std::istringstream input{SerializeSubscriberRegistrationRequest(request) + " unexpected"};
    EXPECT_FALSE(DeserializeSubscriberRegistrationRequest(input, decoded));
}

} // namespace
} // namespace dma_broker
