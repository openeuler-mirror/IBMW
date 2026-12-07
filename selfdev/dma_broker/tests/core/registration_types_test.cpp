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

#include "dma_broker/roudi/introspection_types.h"
#include "dma_broker/runtime/registration_types.h"
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

namespace dma_broker {
namespace {

TEST(RegistrationTypes, FixedStringsRejectOverflowWithoutChangingDestination)
{
    char destination[8]{};
    ASSERT_TRUE(AssignFixedString(destination, "valid"));
    EXPECT_FALSE(AssignFixedString(destination, std::string(8U, 'x')));
    EXPECT_EQ(FixedString(destination), "valid");
}

TEST(RegistrationTypes, ServiceDescriptionNormalizesRosTopicAndMapsBrokerTopic)
{
    const auto service = MakeServiceDescription("dma_broker_msgs/msg/MotorFrame16", "sensorhub/arm_motor",
                                                InterfaceSource::DMA_DATA_MANAGER);

    EXPECT_EQ(FixedString(service.service), "dma_broker_msgs/msg/MotorFrame16");
    EXPECT_EQ(FixedString(service.instance), "/sensorhub/arm_motor");
    EXPECT_EQ(FixedString(service.event), "data");
    EXPECT_EQ(service.interfaceSource, static_cast<uint16_t>(InterfaceSource::DMA_DATA_MANAGER));
    EXPECT_EQ(BrokerTopicFromService(service), "sensorhub/arm_motor");

    const auto internal = IntrospectionServiceDescription(PORT_INTROSPECTION_EVENT);
    EXPECT_EQ(BrokerTopicFromService(internal), PORT_INTROSPECTION_TOPIC);
}

TEST(RegistrationTypes, TypeCompatibilityUsesTypeNameAndKnownClassHash)
{
    auto lhs = registration_test::MakePublisherRequest(1U, 2U).service;
    auto rhs = lhs;
    EXPECT_TRUE(ServiceTypesCompatible(lhs, rhs));

    registration_test::SetClassHash(lhs, 10U);
    EXPECT_TRUE(ServiceTypesCompatible(lhs, rhs));

    registration_test::SetClassHash(rhs, 10U);
    EXPECT_TRUE(ServiceTypesCompatible(lhs, rhs));

    registration_test::SetClassHash(rhs, 20U);
    EXPECT_FALSE(ServiceTypesCompatible(lhs, rhs));

    (void)AssignFixedString(rhs.service, "dma_broker_msgs/msg/DepthFrame1280x720");
    EXPECT_FALSE(ServiceTypesCompatible(lhs, rhs));
}

TEST(RegistrationTypes, EndpointGidIsDeterministicAndIncludesEndpointIdentity)
{
    uint8_t publisher[ENDPOINT_GID_LENGTH]{};
    uint8_t samePublisher[ENDPOINT_GID_LENGTH]{};
    uint8_t subscriber[ENDPOINT_GID_LENGTH]{};
    uint8_t otherEndpoint[ENDPOINT_GID_LENGTH]{};
    uint8_t otherDomain[ENDPOINT_GID_LENGTH]{};

    MakeEndpointGid(publisher, EndpointKind::PUBLISHER, 3U, 9U, 21U, 7U);
    MakeEndpointGid(samePublisher, EndpointKind::PUBLISHER, 3U, 9U, 21U, 7U);
    MakeEndpointGid(subscriber, EndpointKind::SUBSCRIBER, 3U, 9U, 21U, 7U);
    MakeEndpointGid(otherEndpoint, EndpointKind::PUBLISHER, 3U, 9U, 22U, 7U);
    MakeEndpointGid(otherDomain, EndpointKind::PUBLISHER, 3U, 9U, 21U, 8U);

    EXPECT_EQ(std::memcmp(publisher, samePublisher, ENDPOINT_GID_LENGTH), 0);
    EXPECT_NE(std::memcmp(publisher, subscriber, ENDPOINT_GID_LENGTH), 0);
    EXPECT_NE(std::memcmp(publisher, otherEndpoint, ENDPOINT_GID_LENGTH), 0);
    EXPECT_NE(std::memcmp(publisher, otherDomain, ENDPOINT_GID_LENGTH), 0);
    EXPECT_EQ(publisher[0], static_cast<uint8_t>('D'));
    EXPECT_EQ(publisher[1], static_cast<uint8_t>('M'));
    EXPECT_EQ(publisher[2], static_cast<uint8_t>('A'));
    EXPECT_EQ(publisher[3], static_cast<uint8_t>('B'));
    EXPECT_EQ(publisher[5], static_cast<uint8_t>(EndpointKind::PUBLISHER));
    EXPECT_EQ(publisher[8], 3U);
    EXPECT_EQ(publisher[12], 9U);
    EXPECT_EQ(publisher[16], 21U);
    EXPECT_EQ(publisher[20], 7U);
}

} // namespace
} // namespace dma_broker
