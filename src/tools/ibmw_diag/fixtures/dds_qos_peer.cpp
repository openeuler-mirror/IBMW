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

// Native DDS endpoints; independently observe matching by reading real samples.
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>
#include "Header.hpp"
#include "HeaderCdrAux.ipp"
#include "type_support/dds/generic_dds_pubsub_type.h"

namespace {
volatile std::sig_atomic_t stopped = 0;
void Stop(int)
{
    stopped = 1;
}
using Message = ibmw::protocols::common::Header;
namespace fd = eprosima::fastdds::dds;
#if IBMW_DDS_HAS_MODERN_FASTDDS
constexpr auto kOk = fd::RETCODE_OK;
#else
const auto kOk = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
#endif
struct EndpointQos {
    fd::DataWriterQos writer;
    fd::DataReaderQos good;
    fd::DataReaderQos requested;
};

// Writer, compatible reader and policy-specific requested reader QoS.
EndpointQos MakeEndpointQos(const std::string& policy)
{
    EndpointQos qos;
    qos.writer.reliability().kind = fd::RELIABLE_RELIABILITY_QOS;
    qos.good.reliability().kind = fd::RELIABLE_RELIABILITY_QOS;
    qos.requested.reliability().kind = fd::RELIABLE_RELIABILITY_QOS;
    qos.writer.history().depth = qos.good.history().depth = qos.requested.history().depth = 10;
    if (policy == "deadline") {
        qos.writer.deadline().period = {2, 0};
        qos.good.deadline().period = {2, 0};
        qos.requested.deadline().period = {0, 500000000};
        return qos;
    }
    if (policy == "liveliness") {
        qos.requested.liveliness().kind = fd::MANUAL_BY_TOPIC_LIVELINESS_QOS;
        return qos;
    }
    if (policy == "liveliness_lease_duration") {
        qos.writer.liveliness().lease_duration = {2, 0};
        qos.writer.liveliness().announcement_period = {0, 500000000};
        qos.good.liveliness().lease_duration = {2, 0};
        qos.requested.liveliness().lease_duration = {1, 0};
        return qos;
    }
    if (policy == "ownership") {
        qos.requested.ownership().kind = fd::EXCLUSIVE_OWNERSHIP_QOS;
        return qos;
    }
    if (policy == "depth") {
        qos.requested.history().depth = 3;
    }
    return qos;
}

struct PartitionQos {
    fd::PublisherQos publisher;
    fd::SubscriberQos good;
    fd::SubscriberQos requested;
};

PartitionQos MakePartitionQos(const std::string& policy)
{
    PartitionQos qos;
    if (policy == "partition" || policy == "partition_wildcard") {
        qos.publisher.partition().push_back("robot/front");
        qos.good.partition().push_back("robot/front");
        qos.requested.partition().push_back(policy == "partition" ? "robot/back" : "robot/*");
    }
    return qos;
}

void Drain(fd::DataReader* reader, std::ofstream& output)
{
    Message value;
    fd::SampleInfo info;
    while (reader->take_next_sample(&value, &info) == kOk) {
        if (info.valid_data) {
            output << "{\"sequence\":" << value.sequence_num() << "}" << std::endl;
        }
    }
}

// Writes one sample every 40 ms until stopped and logs what each reader received.
void PublishUntilStopped(fd::DataWriter* writer, fd::DataReader* goodReader, fd::DataReader* requestedReader,
                         const std::filesystem::path& directory)
{
    std::ofstream goodLog(directory / "good.jsonl");
    std::ofstream requestedLog(directory / "requested.jsonl");
    std::ofstream sent(directory / "sent.jsonl");
    std::cout << "READY" << std::endl;
    Message value;
    value.frame_id("qos-acceptance");
    uint32_t sequence = 0;
    while (!stopped) {
        value.sequence_num(++sequence);
        writer->write(&value);
        sent << "{\"sequence\":" << sequence << "}" << std::endl;
        Drain(goodReader, goodLog);
        Drain(requestedReader, requestedLog);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4) {
        return 2;
    }
    try {
        const auto domain = static_cast<uint32_t>(std::stoul(argv[1]));
        const std::string policy = argv[2];
        const std::filesystem::path directory = argv[3];
        auto* factory = fd::DomainParticipantFactory::get_instance();
        auto* publisherParticipant = factory->create_participant(domain, fd::PARTICIPANT_QOS_DEFAULT);
        auto* subscriberParticipant = factory->create_participant(domain, fd::PARTICIPANT_QOS_DEFAULT);
        if (!publisherParticipant || !subscriberParticipant) {
            throw std::runtime_error("Cannot create DDS participants");
        }
        fd::TypeSupport type(new ibmw::dds::GenericDdsPubSubType<Message>("ibmw::protocols::common::Header"));
        type.register_type(publisherParticipant);
        type.register_type(subscriberParticipant);
        auto* publisherTopic =
            publisherParticipant->create_topic("/diag/qos", type.get_type_name(), fd::TOPIC_QOS_DEFAULT);
        auto* subscriberTopic =
            subscriberParticipant->create_topic("/diag/qos", type.get_type_name(), fd::TOPIC_QOS_DEFAULT);
        const EndpointQos endpointQos = MakeEndpointQos(policy);
        const PartitionQos partitionQos = MakePartitionQos(policy);
        auto* publisher = publisherParticipant->create_publisher(partitionQos.publisher);
        auto* goodSubscriber = subscriberParticipant->create_subscriber(partitionQos.good);
        auto* requestedSubscriber = subscriberParticipant->create_subscriber(partitionQos.requested);
        auto* writer = publisher->create_datawriter(publisherTopic, endpointQos.writer);
        auto* goodReader = goodSubscriber->create_datareader(subscriberTopic, endpointQos.good);
        auto* requestedReader = requestedSubscriber->create_datareader(subscriberTopic, endpointQos.requested);
        if (!writer || !goodReader || !requestedReader) {
            throw std::runtime_error("Cannot create DDS endpoints");
        }
        if (std::signal(SIGTERM, Stop) == SIG_ERR || std::signal(SIGINT, Stop) == SIG_ERR) {
            throw std::runtime_error("Cannot install the SIGINT/SIGTERM handlers");
        }
        PublishUntilStopped(writer, goodReader, requestedReader, directory);
        publisherParticipant->delete_contained_entities();
        subscriberParticipant->delete_contained_entities();
        factory->delete_participant(publisherParticipant);
        factory->delete_participant(subscriberParticipant);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
