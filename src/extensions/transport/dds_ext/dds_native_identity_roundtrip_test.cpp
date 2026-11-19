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

#include "dds_ext/fastdds_compat.h"
#include "dds_ext/internal/dds_comm_trace.h"

#ifdef IBMW_ENABLE_COMM_TRACE
#include "dds_ext/dds_bus.h"
#include "dds_ext/dds_transport_driver.h"
#include "dds_types/util/dds_type_support.h"
#include "engine/transport/transport_catalog.h"
#include "engine/transport/transport_driver_dispatcher.h"
#include "engine/transport/transport_framework_async_filter.h"
#include "observability/comm_trace.h"
#include "cpp/transport/transport_handle.h"
#endif

#include "DdsGenericMsg.hpp"
#if IBMW_FASTDDS_V3_PLUS
#include "DdsGenericMsgPubSubTypes.hpp"
#else
#include "DdsGenericMsgCdrAux.ipp"
#include "dds_types/util/generic_dds_pubsub_type.h"
#endif

#include <algorithm>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <iostream>
#include <climits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#ifdef IBMW_ENABLE_COMM_TRACE
#include <yaml-cpp/yaml.h>
#endif

#include <fastcdr/config.h>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>
#include <gtest/gtest.h>

namespace ibmw::extensions::dds_extension {
namespace {

using namespace std::chrono_literals;
namespace dds = eprosima::fastdds::dds;
namespace compat = fastdds_compat;

class ParticipantOwner final {
public:
    explicit ParticipantOwner(dds::DomainParticipant* participant) : participant_(participant) {}

    ~ParticipantOwner() { Shutdown(); }

    void Shutdown()
    {
        if (participant_ != nullptr) {
            participant_->delete_contained_entities();
            dds::DomainParticipantFactory::get_instance()->delete_participant(participant_);
            participant_ = nullptr;
        }
    }

    ParticipantOwner(const ParticipantOwner&) = delete;
    ParticipantOwner& operator=(const ParticipantOwner&) = delete;

private:
    dds::DomainParticipant* participant_;
};

template <typename Predicate>
bool WaitUntil(Predicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return predicate();
}

std::string PrintDladdr(const char* label, void* symbol)
{
    Dl_info info{};
    if (symbol != nullptr && dladdr(symbol, &info) != 0 && info.dli_fname != nullptr) {
        std::cout << "provenance " << label << " library=" << info.dli_fname << '\n';
        return info.dli_fname;
    } else {
        std::cout << "provenance " << label << " library=<dladdr-failed>\n";
        return {};
    }
}

#ifdef IBMW_EXPECTED_DDS_PREFIX
bool IsUnderExpectedPrefix(const std::string& path)
{
    char resolvedPath[PATH_MAX]{};
    char resolvedPrefix[PATH_MAX]{};
    if (realpath(path.c_str(), resolvedPath) == nullptr ||
        realpath(IBMW_EXPECTED_DDS_PREFIX, resolvedPrefix) == nullptr) {
        return false;
    }
    const std::string pathWithSlash = std::string(resolvedPath) + "/";
    const std::string prefixWithSlash = std::string(resolvedPrefix) + "/";
    return pathWithSlash.rfind(prefixWithSlash, 0) == 0;
}
#endif

bool PrintProvenance()
{
#if IBMW_FASTDDS_V3_PLUS
    std::cout << "provenance FastDDS compile=" << FASTDDS_VERSION_STR << '\n';
#else
    std::cout << "provenance FastDDS compile=" << FASTRTPS_VERSION_STR << '\n';
#endif
    std::cout << "provenance FastCDR compile=" << FASTCDR_VERSION_STR << '\n';

    auto* factorySymbol = reinterpret_cast<void*>(&dds::DomainParticipantFactory::get_instance);
    const std::string fastddsLibrary = PrintDladdr("FastDDS", factorySymbol);
    const std::string fastcdrLibrary =
        PrintDladdr("FastCDR", dlsym(RTLD_DEFAULT, "_ZN8eprosima7fastcdr3Cdr23serialize_encapsulationEv"));
#ifdef IBMW_EXPECTED_DDS_PREFIX
    EXPECT_TRUE(IsUnderExpectedPrefix(fastddsLibrary))
        << "FastDDS runtime library escaped " << IBMW_EXPECTED_DDS_PREFIX;
    EXPECT_TRUE(IsUnderExpectedPrefix(fastcdrLibrary))
        << "FastCDR runtime library escaped " << IBMW_EXPECTED_DDS_PREFIX;
#endif
    return !fastddsLibrary.empty() && !fastcdrLibrary.empty();
}

bool GuidEqual(const compat::SampleIdentity& lhs, const compat::SampleIdentity& rhs)
{
    return std::memcmp(lhs.writer_guid().guidPrefix.value, rhs.writer_guid().guidPrefix.value,
                       sizeof(lhs.writer_guid().guidPrefix.value)) == 0 &&
           std::memcmp(lhs.writer_guid().entityId.value, rhs.writer_guid().entityId.value,
                       sizeof(lhs.writer_guid().entityId.value)) == 0;
}

bool GuidKnown(const compat::SampleIdentity& identity)
{
    uint8_t combined = 0;
    for (uint8_t value : identity.writer_guid().guidPrefix.value) {
        combined |= value;
    }
    for (uint8_t value : identity.writer_guid().entityId.value) {
        combined |= value;
    }
    return combined != 0;
}

dds::TypeSupport MakeTypeSupport()
{
#if IBMW_FASTDDS_V3_PLUS
    return dds::TypeSupport(new ibmw::dds::GenericMsgPubSubType());
#else
    return dds::TypeSupport(new ibmw::dds::GenericDdsPubSubType<ibmw::dds::GenericMsg>("ibmw::dds::dds_::GenericMsg_"));
#endif
}

#ifdef IBMW_ENABLE_COMM_TRACE
const ibmw_type_support_base_t* GenericMsgTypeSupport()
{
    return ibmw::dds::GetDdsMessageTypeSupport<ibmw::dds::GenericMsg>(MakeTypeSupport().get_type_name());
}

constexpr size_t GUID_SIZE = 16;
// Fixed timestamp returned by the fake core envelope clock.
constexpr uint64_t FAKE_ENVELOPE_CLOCK_NS = 777;

bool GuidBytesEqual(const uint8_t lhs[GUID_SIZE], const uint8_t rhs[GUID_SIZE])
{
    return std::memcmp(lhs, rhs, GUID_SIZE) == 0;
}

bool SequenceEqual(const comm_trace::Event& event, const comm_trace::SampleKey& key)
{
    return event.sequence_high == key.sequence_high && event.sequence_low == key.sequence_low;
}

bool SequenceEqual(const comm_trace::ExactEvent& event, const comm_trace::SampleKey& key)
{
    return event.sequence_high == key.sequence_high && event.sequence_low == key.sequence_low;
}

bool IsPlain(const dds::TypeSupport& type)
{
#if IBMW_FASTDDS_V3_PLUS
    return type->is_plain(dds::DEFAULT_DATA_REPRESENTATION);
#else
    return type->is_plain();
#endif
}

uint64_t CoreEnvelopeClock() noexcept
{
    return FAKE_ENVELOPE_CLOCK_NS;
}
#endif

#ifndef IBMW_ENABLE_COMM_TRACE
TEST(DdsNativeIdentityRoundTrip, WriterAssignedIdentityReachesReaderUnchanged)
{
    ASSERT_TRUE(PrintProvenance());

    dds::DomainParticipantQos participantQos;
    participantQos.name("ibmw_native_identity_roundtrip");
    auto* factory = dds::DomainParticipantFactory::get_instance();
    auto* participant = factory->create_participant(0, participantQos);
    ASSERT_NE(participant, nullptr);
    ParticipantOwner participantOwner(participant);

    dds::TypeSupport type = MakeTypeSupport();
    ASSERT_EQ(type.register_type(participant), compat::kReturnCodeOk);

    const std::string unique =
        std::to_string(getpid()) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    auto* topic =
        participant->create_topic("ibmw_native_identity_" + unique, type.get_type_name(), dds::TOPIC_QOS_DEFAULT);
    ASSERT_NE(topic, nullptr);
    auto* publisher = participant->create_publisher(dds::PUBLISHER_QOS_DEFAULT);
    auto* subscriber = participant->create_subscriber(dds::SUBSCRIBER_QOS_DEFAULT);
    ASSERT_NE(publisher, nullptr);
    ASSERT_NE(subscriber, nullptr);

    dds::DataWriterQos writerQos = dds::DATAWRITER_QOS_DEFAULT;
    dds::DataReaderQos readerQos = dds::DATAREADER_QOS_DEFAULT;
    writerQos.reliability().kind = dds::RELIABLE_RELIABILITY_QOS;
    readerQos.reliability().kind = dds::RELIABLE_RELIABILITY_QOS;
    auto* writer = publisher->create_datawriter(topic, writerQos);
    auto* reader = subscriber->create_datareader(topic, readerQos);
    ASSERT_NE(writer, nullptr);
    ASSERT_NE(reader, nullptr);

    ASSERT_TRUE(WaitUntil(
        [&writer] {
            dds::PublicationMatchedStatus status{};
            return writer->get_publication_matched_status(status) == compat::kReturnCodeOk && status.current_count > 0;
        },
        5s))
        << "writer and reader did not match before timeout";

    const uint64_t payloadToken = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                                  static_cast<uint64_t>(getpid());
    std::vector<uint8_t> payload(sizeof(payloadToken));
    std::copy_n(reinterpret_cast<const uint8_t*>(&payloadToken), sizeof(payloadToken), payload.data());
    ibmw::dds::GenericMsg sent;
    sent.serialization_type("id");
    sent.data(payload);
    sent.msg_context({});

    compat::WriteParams writeParams;
    ASSERT_TRUE(compat::WriteWithParams(writer, &sent, writeParams));
    const compat::SampleIdentity writtenIdentity = compat::WrittenSampleIdentity(writeParams);

    ibmw::dds::GenericMsg received;
    dds::SampleInfo sampleInfo{};
    ASSERT_TRUE(WaitUntil(
        [&reader, &received, &sampleInfo] {
            const auto result = reader->take_next_sample(&received, &sampleInfo);
            return result == compat::kReturnCodeOk && sampleInfo.valid_data;
        },
        5s))
        << "reader did not receive valid data before timeout";

    EXPECT_EQ(received.serialization_type(), sent.serialization_type());
    EXPECT_EQ(received.data(), payload);
    EXPECT_EQ(received.msg_context(), sent.msg_context());

    const compat::SampleIdentity& receivedIdentity = compat::ReceivedSampleIdentity(sampleInfo);
    ASSERT_TRUE(GuidKnown(writtenIdentity));
    ASSERT_FALSE(writtenIdentity.sequence_number().high == -1 && writtenIdentity.sequence_number().low == 0);
    EXPECT_TRUE(GuidEqual(writtenIdentity, receivedIdentity));
    EXPECT_EQ(writtenIdentity.sequence_number().high, receivedIdentity.sequence_number().high);
    EXPECT_EQ(writtenIdentity.sequence_number().low, receivedIdentity.sequence_number().low);
}
#else
TEST(DdsNativeIdentityRoundTrip, OrdinaryNonPlainSingleDriverSyncCallbackPreservesIdentity)
{
    ASSERT_TRUE(PrintProvenance());

    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    setenv("MW_PERF_CAPABILITY_ID", comm_trace::kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    comm_trace::ResetForTest();
    ASSERT_TRUE(comm_trace::Initialize());
    comm_trace::SetExactEnabledForTest(true);

    const uint32_t domainId = 100U + static_cast<uint32_t>(getpid() % 100);
    const std::string unique =
        std::to_string(getpid()) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string ibmwTopic = "identity_callback_" + unique;
    const auto* typeSupport = GenericMsgTypeSupport();
    ASSERT_NE(typeSupport, nullptr);
    const std::string msgType(typeSupport->type_name(typeSupport->ctx).str,
                              typeSupport->type_name(typeSupport->ctx).len);
    std::string encodedType = msgType;
    std::replace(encodedType.begin(), encodedType.end(), ':', '_');
    std::replace(encodedType.begin(), encodedType.end(), '.', '_');
    const std::string ddsTopic = ibmwTopic + "_native_" + encodedType;

    DdsBus bus(domainId, "ibmw_identity_driver_" + unique);
    bus.Initialize();
    DdsTransportDriver driver(bus);
    YAML::Node options;
    options["subscribers"][0]["topic"] = ibmwTopic;
    options["subscribers"][0]["loan_mode"] = "sync";
    driver.Initialize(options);

    runtime::core::transport::TransportCatalog catalog;
    runtime::core::transport::FrameworkAsyncTransportFilterBus publishFilters;
    runtime::core::transport::FrameworkAsyncTransportFilterBus subscribeFilters;
    runtime::core::transport::TransportDriverDispatcher dispatcher;
    dispatcher.SetTransportCatalog(&catalog);
    dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
    dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&subscribeFilters);
    dispatcher.SetPubTopicsDriversRules({{".*", {"dds"}}});
    dispatcher.SetSubTopicsDriversRules({{".*", {"dds"}}});
    dispatcher.RegisterTransportDriver(&driver);
    dispatcher.Initialize();

    std::mutex callbackMutex;
    std::condition_variable callbackCv;
    std::atomic<uint32_t> callbackCount{0};
    ibmw::dds::GenericMsg callbackPayload;
    ibmw::transport::MessageCallback callback(
        [&callbackMutex, &callbackPayload, &callbackCount, &callbackCv](
            const ibmw_transport_context_base_t*, const void* message, ibmw_function_base_t* release) {
            {
                std::lock_guard<std::mutex> lock(callbackMutex);
                callbackPayload = *static_cast<const ibmw::dds::GenericMsg*>(message);
                callbackCount.fetch_add(1, std::memory_order_relaxed);
            }
            ibmw::transport::SubscriberReleaseCallback releaseCallback(release);
            releaseCallback();
            callbackCv.notify_one();
        });
    ASSERT_TRUE(dispatcher.OnMessage(
        runtime::core::transport::MessageHandlerAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                                  .module_name = "identity_test_module",
                                                                  .topic_name = ibmwTopic,
                                                                  .msg_type_support = typeSupport,
                                                                  .callback = callback.NativeHandle()}));
    const auto* registeredHandler =
        catalog.GetMessageHandlerWrapperPtr(msgType, ibmwTopic, "identity_test_pkg", "identity_test_module");
    ASSERT_NE(registeredHandler, nullptr);
    const auto subDrivers = dispatcher.GetSubTopicDriverInfo();
    const auto subDriverIt = subDrivers.find(ibmwTopic);
    ASSERT_NE(subDriverIt, subDrivers.end());
    ASSERT_EQ(subDriverIt->second.size(), 1U);
    EXPECT_EQ(subDriverIt->second.front(), "dds");
    const uint64_t callbackRegistrationId = registeredHandler->callback_registration_id;
    ASSERT_NE(callbackRegistrationId, 0U);
    ASSERT_TRUE(dispatcher.RegisterSendType(
        runtime::core::transport::RegisterSendTypeAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                                    .module_name = "identity_test_module",
                                                                    .topic_name = ibmwTopic,
                                                                    .msg_type_support = typeSupport}));
    dispatcher.Start();

    dds::TypeSupport nativeType = MakeTypeSupport();
    ASSERT_FALSE(IsPlain(nativeType));
    auto* writer = driver.GetDataWriter(ddsTopic);
    ASSERT_NE(writer, nullptr);
    ASSERT_TRUE(WaitUntil([&driver, &ddsTopic] { return driver.GetPublicationMatchedCount(ddsTopic) == 1; }, 5s))
        << "driver writer did not match the driver reader";

    const uint64_t payloadToken = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                                  static_cast<uint64_t>(getpid());
    std::vector<uint8_t> payload(sizeof(payloadToken));
    std::copy_n(reinterpret_cast<const uint8_t*>(&payloadToken), sizeof(payloadToken), payload.data());
    ibmw::dds::GenericMsg sent;
    sent.serialization_type("id");
    sent.data(payload);
    sent.msg_context({});

    runtime::core::observability::comm_trace::SetClockForTest(&CoreEnvelopeClock);
    runtime::core::observability::comm_trace::SetModeForTest(
        runtime::core::observability::comm_trace::RuntimeMode::full);
    dispatcher.Send(
        runtime::core::transport::SendAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                        .module_name = "identity_test_module",
                                                        .topic_name = ibmwTopic,
                                                        .msg_type = ibmw_string_view_t{msgType.data(), msgType.size()},
                                                        .ctx_ptr = nullptr,
                                                        .msg_ptr = &sent});

    {
        std::unique_lock<std::mutex> lock(callbackMutex);
        ASSERT_TRUE(callbackCv.wait_for(lock, 5s, [&callbackCount] {
            return callbackCount.load(std::memory_order_relaxed) == 1;
        })) << "driver callback did not complete before timeout";
    }
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(callbackCount.load(std::memory_order_relaxed), 1U);
    EXPECT_EQ(callbackPayload.serialization_type(), sent.serialization_type());
    EXPECT_EQ(callbackPayload.data(), sent.data());
    EXPECT_EQ(callbackPayload.msg_context(), sent.msg_context());

    comm_trace::SetExactEnabledForTest(false);
    const auto* stageQuery = ibmw_dds_comm_trace_query_v1();
    ASSERT_NE(stageQuery, nullptr);
    std::vector<comm_trace::Event> stageEvents(8);
    const size_t stageCount = stageQuery->drain(stageEvents.data(), stageEvents.size());
    stageEvents.resize(stageCount);
    ASSERT_EQ(stageEvents.size(), 3U);
    const auto findStage = [&stageEvents](comm_trace::EventKind kind) -> const comm_trace::Event* {
        const auto it = std::find_if(stageEvents.begin(), stageEvents.end(), [kind](const comm_trace::Event& event) {
            return event.kind == static_cast<uint8_t>(kind);
        });
        return it == stageEvents.end() ? nullptr : &*it;
    };
    const auto* publishEvent = findStage(comm_trace::EventKind::publish_write);
    const auto* takeEvent = findStage(comm_trace::EventKind::take_receive);
    const auto* dispatchEvent = findStage(comm_trace::EventKind::dispatch);
    ASSERT_NE(publishEvent, nullptr);
    ASSERT_NE(takeEvent, nullptr);
    ASSERT_NE(dispatchEvent, nullptr);
    comm_trace::SampleKey writtenKey{};
    std::copy_n(publishEvent->writer_guid, sizeof(writtenKey.writer_guid), writtenKey.writer_guid);
    writtenKey.sequence_high = publishEvent->sequence_high;
    writtenKey.sequence_low = publishEvent->sequence_low;
    ASSERT_TRUE(comm_trace::SampleKeyValid(writtenKey));
    EXPECT_TRUE(comm_trace::WriterMatches(writtenKey, writer->guid()));
    EXPECT_EQ(publishEvent->start_timestamp_ns, FAKE_ENVELOPE_CLOCK_NS);
    for (const auto& event : stageEvents) {
        EXPECT_EQ(event.status, 0U);
        EXPECT_EQ(event.schema_version, comm_trace::kSchemaVersion);
        EXPECT_TRUE(GuidBytesEqual(event.writer_guid, writtenKey.writer_guid));
        EXPECT_TRUE(SequenceEqual(event, writtenKey));
        EXPECT_LE(event.start_timestamp_ns, event.end_timestamp_ns);
    }
    uint8_t writerGuid[16]{};
    comm_trace::CopyGuid(writer->guid(), writerGuid);
    EXPECT_TRUE(GuidBytesEqual(publishEvent->writer_guid, writerGuid));
    EXPECT_FALSE(comm_trace::GuidBytesKnown(publishEvent->reader_guid));
    EXPECT_TRUE(comm_trace::GuidBytesKnown(takeEvent->reader_guid));
    EXPECT_TRUE(GuidBytesEqual(takeEvent->reader_guid, dispatchEvent->reader_guid));
    EXPECT_LE(publishEvent->start_timestamp_ns, takeEvent->start_timestamp_ns);
    EXPECT_LE(takeEvent->end_timestamp_ns, dispatchEvent->start_timestamp_ns);

    const comm_trace::ExactQuery* exactQuery = comm_trace::ExactQueryInternal();
    ASSERT_NE(exactQuery, nullptr);
    comm_trace::ExactEvent exactEvent{};
    ASSERT_EQ(exactQuery->drain(&exactEvent, 1), 1U);
    EXPECT_EQ(exactQuery->drain(&exactEvent, 1), 0U);
    EXPECT_EQ(exactEvent.kind, static_cast<uint8_t>(comm_trace::ExactEventKind::callback_span));
    EXPECT_EQ(exactEvent.status, 0U);
    EXPECT_EQ(exactEvent.schema_version, comm_trace::kSchemaVersion);
    EXPECT_EQ(exactEvent.callback_registration_id, callbackRegistrationId);
    EXPECT_TRUE(GuidBytesEqual(exactEvent.writer_guid, writtenKey.writer_guid));
    EXPECT_TRUE(SequenceEqual(exactEvent, writtenKey));
    EXPECT_TRUE(GuidBytesEqual(exactEvent.reader_guid, takeEvent->reader_guid));
    EXPECT_LE(dispatchEvent->start_timestamp_ns, exactEvent.start_timestamp_ns);
    EXPECT_LE(exactEvent.start_timestamp_ns, exactEvent.end_timestamp_ns);
    EXPECT_LE(exactEvent.end_timestamp_ns, dispatchEvent->end_timestamp_ns);

    const auto stageSnapshot = stageQuery->snapshot();
    EXPECT_EQ(stageSnapshot.pending, 0U);
    EXPECT_EQ(stageSnapshot.dropped, 0U);
    EXPECT_EQ(stageSnapshot.invalid_identity, 0U);
    EXPECT_EQ(stageSnapshot.unsupported_async, 0U);
    const auto exactSnapshot = exactQuery->snapshot();
    EXPECT_EQ(exactSnapshot.pending, 0U);
    EXPECT_EQ(exactSnapshot.dropped, 0U);
    EXPECT_EQ(exactSnapshot.invalid_identity, 0U);
    EXPECT_EQ(exactSnapshot.missing_registration, 0U);
    EXPECT_EQ(exactSnapshot.unsupported_async, 0U);
    EXPECT_EQ(exactSnapshot.unsupported_multi_handler, 0U);

    dispatcher.Shutdown();
    bus.Shutdown();
    comm_trace::Shutdown();
}
#endif

} // namespace
} // namespace ibmw::extensions::dds_extension
