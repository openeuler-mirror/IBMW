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

#include "extension_api/ibmw_discovery_provider.h"
#include "dds_ext/fastdds_compat.h"
#include "DdsGenericMsg.hpp"
#if IBMW_FASTDDS_V3_PLUS
#include "DdsGenericMsgPubSubTypes.hpp"
#else
#include "DdsGenericMsgCdrAux.ipp"
#include "dds_types/util/generic_dds_pubsub_type.h"
#endif

#include <algorithm>
#include <memory>
#include <unistd.h>
#include <gtest/gtest.h>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

namespace ibmw::discovery {
namespace {
using namespace std::chrono_literals;
namespace dds = eprosima::fastdds::dds;
namespace compat = ibmw::extensions::dds_extension::fastdds_compat;
using Clock = std::chrono::steady_clock;

auto MakeProvider()
{
    const auto api = IbmwDiscoveryEntryV1();
    return std::unique_ptr<DiscoveryProvider, decltype(api.destroy)>(api.create(), api.destroy);
}

struct ParticipantDeleter {
    void operator()(dds::DomainParticipant* participant) const
    {
        participant->delete_contained_entities();
        dds::DomainParticipantFactory::get_instance()->delete_participant(participant);
    }
};
using Participant = std::unique_ptr<dds::DomainParticipant, ParticipantDeleter>;

dds::TypeSupport MakeType()
{
#if IBMW_FASTDDS_V3_PLUS
    return dds::TypeSupport(new ibmw::dds::GenericMsgPubSubType());
#else
    return dds::TypeSupport(new ibmw::dds::GenericDdsPubSubType<ibmw::dds::GenericMsg>("ibmw::dds::dds_::GenericMsg_"));
#endif
}

DiscoverySnapshot WaitFor(DiscoveryProvider& provider, size_t count)
{
    const auto deadline = Clock::now() + 5s;
    DiscoverySnapshot snapshot;
    do {
        snapshot = provider.Query(Clock::now() + 50ms);
        if (snapshot.endpoints.size() == count) {
            break;
        }
    } while (Clock::now() < deadline);
    return snapshot;
}

// Writer with every policy the provider maps set to a non-default value.
dds::DataWriterQos MappedWriterQos()
{
    constexpr int32_t deadlineSeconds = 2;
    constexpr int32_t lifespanSeconds = 3;
    constexpr int32_t leaseSeconds = 4;
    dds::DataWriterQos writerQos;
    writerQos.reliability().kind = dds::RELIABLE_RELIABILITY_QOS;
    writerQos.durability().kind = dds::TRANSIENT_LOCAL_DURABILITY_QOS;
    writerQos.deadline().period = {deadlineSeconds, 0};
    writerQos.lifespan().duration = {lifespanSeconds, 0};
    writerQos.liveliness().kind = dds::MANUAL_BY_TOPIC_LIVELINESS_QOS;
    writerQos.liveliness().lease_duration = {leaseSeconds, 0};
    writerQos.ownership().kind = dds::EXCLUSIVE_OWNERSHIP_QOS;
    return writerQos;
}

dds::DataReaderQos MappedReaderQos()
{
    dds::DataReaderQos readerQos;
    readerQos.reliability().kind = dds::BEST_EFFORT_RELIABILITY_QOS;
    readerQos.durability().kind = dds::VOLATILE_DURABILITY_QOS;
    return readerQos;
}

template <typename Policies>
void ExpectMappedQos(EndpointRole role, const Policies& qos)
{
    if (role == EndpointRole::kPublisher) {
        EXPECT_EQ(qos.at("reliability"), "reliable");
        EXPECT_EQ(qos.at("durability"), "transient_local");
        EXPECT_EQ(qos.at("deadline"), "2 s 0 ns");
        EXPECT_EQ(qos.at("lifespan"), "3 s 0 ns");
        EXPECT_EQ(qos.at("liveliness"), "manual_by_topic");
        EXPECT_EQ(qos.at("liveliness_lease_duration"), "4 s 0 ns");
        EXPECT_EQ(qos.at("ownership"), "exclusive");
    } else {
        EXPECT_EQ(qos.at("reliability"), "best_effort");
        EXPECT_EQ(qos.at("durability"), "volatile");
        EXPECT_EQ(qos.at("deadline"), "infinite");
        EXPECT_EQ(qos.at("liveliness"), "automatic");
        EXPECT_EQ(qos.at("ownership"), "shared");
        EXPECT_FALSE(qos.contains("lifespan"));
    }
}

TEST(DdsDiscoveryTest, DiscoversSilentEndpointsMapsQosAndRemovesCachedEndpoints)
{
    const auto domain = static_cast<uint32_t>(80 + ::getpid() % 50);
    auto provider = MakeProvider();
    provider->Start({.backend = DiscoveryBackend::kDds, .domain_id = domain});
    Participant participant(
        dds::DomainParticipantFactory::get_instance()->create_participant(domain, dds::PARTICIPANT_QOS_DEFAULT));
    ASSERT_TRUE(participant);
    auto type = MakeType();
    ASSERT_EQ(type.register_type(participant.get()), compat::kReturnCodeOk);
    const auto topicName = "_ibmw_discovery_test_" + std::to_string(::getpid());
    auto* topic = participant->create_topic(topicName, type.get_type_name(), dds::TOPIC_QOS_DEFAULT);
    ASSERT_NE(topic, nullptr);
    auto* publisher = participant->create_publisher(dds::PUBLISHER_QOS_DEFAULT);
    auto* subscriber = participant->create_subscriber(dds::SUBSCRIBER_QOS_DEFAULT);
    ASSERT_NE(publisher, nullptr);
    ASSERT_NE(subscriber, nullptr);
    auto* writer = publisher->create_datawriter(topic, MappedWriterQos());
    ASSERT_NE(writer, nullptr);
    auto* reader = subscriber->create_datareader(topic, MappedReaderQos());
    ASSERT_NE(reader, nullptr);
    const auto snapshot = WaitFor(*provider, 2);
    ASSERT_TRUE(snapshot.Succeeded());
    ASSERT_EQ(snapshot.endpoints.size(), 2u);
    EXPECT_EQ(snapshot.endpoints[0].participant_id, snapshot.endpoints[1].participant_id);
    EXPECT_NE(snapshot.endpoints[0].endpoint_id, snapshot.endpoints[1].endpoint_id);
    for (const auto& endpoint : snapshot.endpoints) {
        EXPECT_EQ(endpoint.source.domain, std::to_string(domain));
        EXPECT_EQ(endpoint.wire_topic_name, topicName);
        EXPECT_EQ(endpoint.wire_type_name, type.get_type_name());
        EXPECT_EQ(endpoint.serialization_type, "cdr");
        EXPECT_TRUE(endpoint.hidden);
        EXPECT_FALSE(endpoint.participant_id.empty());
        EXPECT_EQ(endpoint.available_drivers, std::vector<std::string>{"dds"});
        ExpectMappedQos(endpoint.role, endpoint.qos.policies);
    }
    ASSERT_EQ(subscriber->delete_datareader(reader), compat::kReturnCodeOk);
    const auto remaining = WaitFor(*provider, 1);
    ASSERT_EQ(remaining.endpoints.size(), 1u);
    EXPECT_EQ(remaining.endpoints.front().role, EndpointRole::kPublisher);
    participant.reset();
    EXPECT_TRUE(WaitFor(*provider, 0).endpoints.empty());
    provider->Stop();
    provider->Start({.backend = DiscoveryBackend::kDds, .domain_id = domain});
    EXPECT_TRUE(provider->Query(Clock::now() + 100ms).endpoints.empty());
}

TEST(DdsDiscoveryTest, EnforcesProviderLifecycle)
{
    auto provider = MakeProvider();
    provider->Stop();
    EXPECT_THROW(provider->Query(Clock::now()), std::logic_error);
    EXPECT_THROW(provider->Start({.backend = DiscoveryBackend::kZenoh}), std::invalid_argument);
    provider->Start({.backend = DiscoveryBackend::kDds, .domain_id = 131});
    EXPECT_THROW(provider->Start({.backend = DiscoveryBackend::kDds, .domain_id = 131}), std::logic_error);
    EXPECT_TRUE(provider->Query(Clock::now()).Succeeded());
    provider->Stop();
    provider->Stop();
}
} // namespace
} // namespace ibmw::discovery
