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
    const std::string escaped = std::string(" runtime library escaped ") + IBMW_EXPECTED_DDS_PREFIX;
    EXPECT_TRUE(IsUnderExpectedPrefix(fastddsLibrary)) << "FastDDS" << escaped;
    EXPECT_TRUE(IsUnderExpectedPrefix(fastcdrLibrary)) << "FastCDR" << escaped;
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

std::string UniqueSuffix()
{
    return std::to_string(getpid()) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

// Fills the sample with a payload unique to this run and returns the payload.
std::vector<uint8_t> FillUniqueSample(ibmw::dds::GenericMsg& sent)
{
    const auto nowTicks = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t payloadToken = nowTicks ^ static_cast<uint64_t>(getpid());
    std::vector<uint8_t> payload(sizeof(payloadToken));
    std::copy_n(reinterpret_cast<const uint8_t*>(&payloadToken), sizeof(payloadToken), payload.data());
    sent.serialization_type("id");
    sent.data(payload);
    sent.msg_context({});
    return payload;
}

void ExpectSameSample(const ibmw::dds::GenericMsg& received, const ibmw::dds::GenericMsg& sent)
{
    EXPECT_EQ(received.serialization_type(), sent.serialization_type());
    EXPECT_EQ(received.data(), sent.data());
    EXPECT_EQ(received.msg_context(), sent.msg_context());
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
void ExpectIdentityPreserved(const compat::SampleIdentity& writtenIdentity,
                             const compat::SampleIdentity& receivedIdentity)
{
    ASSERT_TRUE(GuidKnown(writtenIdentity));
    ASSERT_FALSE(writtenIdentity.sequence_number().high == -1 && writtenIdentity.sequence_number().low == 0);
    EXPECT_TRUE(GuidEqual(writtenIdentity, receivedIdentity));
    EXPECT_EQ(writtenIdentity.sequence_number().high, receivedIdentity.sequence_number().high);
    EXPECT_EQ(writtenIdentity.sequence_number().low, receivedIdentity.sequence_number().low);
}

template <typename Qos>
Qos ReliableQos(Qos qos)
{
    qos.reliability().kind = dds::RELIABLE_RELIABILITY_QOS;
    return qos;
}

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

    const std::string unique = UniqueSuffix();
    auto* topic =
        participant->create_topic("ibmw_native_identity_" + unique, type.get_type_name(), dds::TOPIC_QOS_DEFAULT);
    ASSERT_NE(topic, nullptr);
    auto* publisher = participant->create_publisher(dds::PUBLISHER_QOS_DEFAULT);
    auto* subscriber = participant->create_subscriber(dds::SUBSCRIBER_QOS_DEFAULT);
    ASSERT_NE(publisher, nullptr);
    ASSERT_NE(subscriber, nullptr);

    auto* writer = publisher->create_datawriter(topic, ReliableQos(dds::DATAWRITER_QOS_DEFAULT));
    auto* reader = subscriber->create_datareader(topic, ReliableQos(dds::DATAREADER_QOS_DEFAULT));
    ASSERT_NE(writer, nullptr);
    ASSERT_NE(reader, nullptr);

    auto matched = [&writer] {
        dds::PublicationMatchedStatus status{};
        return writer->get_publication_matched_status(status) == compat::kReturnCodeOk && status.current_count > 0;
    };
    ASSERT_TRUE(WaitUntil(matched, 5s)) << "writer and reader did not match before timeout";

    ibmw::dds::GenericMsg sent;
    const std::vector<uint8_t> payload = FillUniqueSample(sent);

    compat::WriteParams writeParams;
    ASSERT_TRUE(compat::WriteWithParams(writer, &sent, writeParams));
    const compat::SampleIdentity writtenIdentity = compat::WrittenSampleIdentity(writeParams);

    ibmw::dds::GenericMsg received;
    dds::SampleInfo sampleInfo{};
    auto takeValid = [&reader, &received, &sampleInfo] {
        const auto result = reader->take_next_sample(&received, &sampleInfo);
        return result == compat::kReturnCodeOk && sampleInfo.valid_data;
    };
    ASSERT_TRUE(WaitUntil(takeValid, 5s)) << "reader did not receive valid data before timeout";

    EXPECT_EQ(received.serialization_type(), sent.serialization_type());
    EXPECT_EQ(received.data(), payload);
    EXPECT_EQ(received.msg_context(), sent.msg_context());

    ExpectIdentityPreserved(writtenIdentity, compat::ReceivedSampleIdentity(sampleInfo));
}
#else
void EnableExactTrace()
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    setenv("MW_PERF_CAPABILITY_ID", comm_trace::kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    comm_trace::ResetForTest();
    ASSERT_TRUE(comm_trace::Initialize());
    comm_trace::SetExactEnabledForTest(true);
}

std::string MsgTypeName(const ibmw_type_support_base_t* typeSupport)
{
    return std::string(typeSupport->type_name(typeSupport->ctx).str, typeSupport->type_name(typeSupport->ctx).len);
}

std::string NativeDdsTopic(const std::string& ibmwTopic, const std::string& msgType)
{
    std::string encodedType = msgType;
    std::replace(encodedType.begin(), encodedType.end(), ':', '_');
    std::replace(encodedType.begin(), encodedType.end(), '.', '_');
    return ibmwTopic + "_native_" + encodedType;
}

void InitializeSyncSubscriber(DdsTransportDriver& driver, const std::string& ibmwTopic)
{
    YAML::Node options;
    options["subscribers"][0]["topic"] = ibmwTopic;
    options["subscribers"][0]["loan_mode"] = "sync";
    driver.Initialize(options);
}

std::vector<comm_trace::Event> DrainStageEvents(const comm_trace::QueryV1& stageQuery)
{
    // Room for more than the three events one sample produces.
    constexpr size_t maxStageEvents = 8;
    std::vector<comm_trace::Event> stageEvents(maxStageEvents);
    const size_t stageCount = stageQuery.drain(stageEvents.data(), stageEvents.size());
    stageEvents.resize(stageCount);
    return stageEvents;
}

// Dispatcher that routes every topic to the given DDS driver.
struct DdsOnlyDispatcher {
    explicit DdsOnlyDispatcher(DdsTransportDriver& driver)
    {
        dispatcher.SetTransportCatalog(&catalog);
        dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
        dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&subscribeFilters);
        dispatcher.SetPubTopicsDriversRules({{".*", {"dds"}}});
        dispatcher.SetSubTopicsDriversRules({{".*", {"dds"}}});
        dispatcher.RegisterTransportDriver(&driver);
        dispatcher.Initialize();
    }

    runtime::core::transport::TransportCatalog catalog;
    runtime::core::transport::FrameworkAsyncTransportFilterBus publishFilters;
    runtime::core::transport::FrameworkAsyncTransportFilterBus subscribeFilters;
    runtime::core::transport::TransportDriverDispatcher dispatcher;
};

// Keeps the last message delivered to the callback and how many were delivered.
struct CallbackRecorder {
    ibmw::transport::MessageCallback MakeCallback()
    {
        return ibmw::transport::MessageCallback(
            [this](const ibmw_transport_context_base_t*, const void* message, ibmw_function_base_t* release) {
                {
                    std::lock_guard<std::mutex> lock(callbackMutex);
                    callbackPayload = *static_cast<const ibmw::dds::GenericMsg*>(message);
                    callbackCount.fetch_add(1, std::memory_order_relaxed);
                }
                ibmw::transport::SubscriberReleaseCallback releaseCallback(release);
                releaseCallback();
                callbackCv.notify_one();
            });
    }

    bool WaitForOne()
    {
        std::unique_lock<std::mutex> lock(callbackMutex);
        return callbackCv.wait_for(lock, 5s, [this] { return callbackCount.load(std::memory_order_relaxed) == 1; });
    }

    std::mutex callbackMutex;
    std::condition_variable callbackCv;
    std::atomic<uint32_t> callbackCount{0};
    ibmw::dds::GenericMsg callbackPayload;
};

void RegisterIdentityHandler(DdsOnlyDispatcher& harness, const std::string& ibmwTopic,
                             const ibmw_type_support_base_t* typeSupport, const std::string& msgType,
                             ibmw::transport::MessageCallback& callback, uint64_t& callbackRegistrationId)
{
    ASSERT_TRUE(harness.dispatcher.OnMessage(
        runtime::core::transport::MessageHandlerAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                                  .module_name = "identity_test_module",
                                                                  .topic_name = ibmwTopic,
                                                                  .msg_type_support = typeSupport,
                                                                  .callback = callback.NativeHandle()}));
    const auto* registeredHandler =
        harness.catalog.GetMessageHandlerWrapperPtr(msgType, ibmwTopic, "identity_test_pkg", "identity_test_module");
    ASSERT_NE(registeredHandler, nullptr);
    const auto subDrivers = harness.dispatcher.GetSubTopicDriverInfo();
    const auto subDriverIt = subDrivers.find(ibmwTopic);
    ASSERT_NE(subDriverIt, subDrivers.end());
    ASSERT_EQ(subDriverIt->second.size(), 1U);
    EXPECT_EQ(subDriverIt->second.front(), "dds");
    callbackRegistrationId = registeredHandler->callback_registration_id;
    ASSERT_NE(callbackRegistrationId, 0U);
    ASSERT_TRUE(harness.dispatcher.RegisterSendType(
        runtime::core::transport::RegisterSendTypeAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                                    .module_name = "identity_test_module",
                                                                    .topic_name = ibmwTopic,
                                                                    .msg_type_support = typeSupport}));
}

void SendWithFakeClock(DdsOnlyDispatcher& harness, const std::string& ibmwTopic, const std::string& msgType,
                       ibmw::dds::GenericMsg& sent)
{
    runtime::core::observability::comm_trace::SetClockForTest(&CoreEnvelopeClock);
    runtime::core::observability::comm_trace::SetModeForTest(
        runtime::core::observability::comm_trace::RuntimeMode::full);
    harness.dispatcher.Send(
        runtime::core::transport::SendAccessInfoWrapper{.pkg_path = "identity_test_pkg",
                                                        .module_name = "identity_test_module",
                                                        .topic_name = ibmwTopic,
                                                        .msg_type = ibmw_string_view_t{msgType.data(), msgType.size()},
                                                        .ctx_ptr = nullptr,
                                                        .msg_ptr = &sent});
}

// The publish, take and dispatch events of the one sample that was sent.
struct StageEvents {
    comm_trace::SampleKey writtenKey{};
    const comm_trace::Event* publishEvent = nullptr;
    const comm_trace::Event* takeEvent = nullptr;
    const comm_trace::Event* dispatchEvent = nullptr;
};

void FindStageEvents(const std::vector<comm_trace::Event>& stageEvents, StageEvents& stages)
{
    const auto findStage = [&stageEvents](comm_trace::EventKind kind) -> const comm_trace::Event* {
        const auto it = std::find_if(stageEvents.begin(), stageEvents.end(), [kind](const comm_trace::Event& event) {
            return event.kind == static_cast<uint8_t>(kind);
        });
        return it == stageEvents.end() ? nullptr : &*it;
    };
    stages.publishEvent = findStage(comm_trace::EventKind::publish_write);
    stages.takeEvent = findStage(comm_trace::EventKind::take_receive);
    stages.dispatchEvent = findStage(comm_trace::EventKind::dispatch);
    ASSERT_NE(stages.publishEvent, nullptr);
    ASSERT_NE(stages.takeEvent, nullptr);
    ASSERT_NE(stages.dispatchEvent, nullptr);
    std::copy_n(stages.publishEvent->writer_guid, sizeof(stages.writtenKey.writer_guid), stages.writtenKey.writer_guid);
    stages.writtenKey.sequence_high = stages.publishEvent->sequence_high;
    stages.writtenKey.sequence_low = stages.publishEvent->sequence_low;
    ASSERT_TRUE(comm_trace::SampleKeyValid(stages.writtenKey));
}

void ExpectStageEvents(const std::vector<comm_trace::Event>& stageEvents, const StageEvents& stages,
                       const dds::DataWriter* writer)
{
    EXPECT_TRUE(comm_trace::WriterMatches(stages.writtenKey, writer->guid()));
    EXPECT_EQ(stages.publishEvent->start_timestamp_ns, FAKE_ENVELOPE_CLOCK_NS);
    for (const auto& event : stageEvents) {
        EXPECT_EQ(event.status, 0U);
        EXPECT_EQ(event.schema_version, comm_trace::kSchemaVersion);
        EXPECT_TRUE(GuidBytesEqual(event.writer_guid, stages.writtenKey.writer_guid));
        EXPECT_TRUE(SequenceEqual(event, stages.writtenKey));
        EXPECT_LE(event.start_timestamp_ns, event.end_timestamp_ns);
    }
    uint8_t writerGuid[GUID_SIZE]{};
    comm_trace::CopyGuid(writer->guid(), writerGuid);
    EXPECT_TRUE(GuidBytesEqual(stages.publishEvent->writer_guid, writerGuid));
    EXPECT_FALSE(comm_trace::GuidBytesKnown(stages.publishEvent->reader_guid));
    EXPECT_TRUE(comm_trace::GuidBytesKnown(stages.takeEvent->reader_guid));
    EXPECT_TRUE(GuidBytesEqual(stages.takeEvent->reader_guid, stages.dispatchEvent->reader_guid));
    EXPECT_LE(stages.publishEvent->start_timestamp_ns, stages.takeEvent->start_timestamp_ns);
    EXPECT_LE(stages.takeEvent->end_timestamp_ns, stages.dispatchEvent->start_timestamp_ns);
}

void ExpectCallbackSpan(const comm_trace::ExactEvent& exactEvent, uint64_t callbackRegistrationId,
                        const StageEvents& stages)
{
    EXPECT_EQ(exactEvent.kind, static_cast<uint8_t>(comm_trace::ExactEventKind::callback_span));
    EXPECT_EQ(exactEvent.status, 0U);
    EXPECT_EQ(exactEvent.schema_version, comm_trace::kSchemaVersion);
    EXPECT_EQ(exactEvent.callback_registration_id, callbackRegistrationId);
    EXPECT_TRUE(GuidBytesEqual(exactEvent.writer_guid, stages.writtenKey.writer_guid));
    EXPECT_TRUE(SequenceEqual(exactEvent, stages.writtenKey));
    EXPECT_TRUE(GuidBytesEqual(exactEvent.reader_guid, stages.takeEvent->reader_guid));
    EXPECT_LE(stages.dispatchEvent->start_timestamp_ns, exactEvent.start_timestamp_ns);
    EXPECT_LE(exactEvent.start_timestamp_ns, exactEvent.end_timestamp_ns);
    EXPECT_LE(exactEvent.end_timestamp_ns, stages.dispatchEvent->end_timestamp_ns);
}

void ExpectOneCallbackSpan(const comm_trace::ExactQuery& exactQuery, uint64_t callbackRegistrationId,
                           const StageEvents& stages)
{
    comm_trace::ExactEvent exactEvent{};
    ASSERT_EQ(exactQuery.drain(&exactEvent, 1), 1U);
    EXPECT_EQ(exactQuery.drain(&exactEvent, 1), 0U);
    ExpectCallbackSpan(exactEvent, callbackRegistrationId, stages);
}

void ExpectNothingLost(const comm_trace::QueryV1* stageQuery, const comm_trace::ExactQuery* exactQuery)
{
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
}

TEST(DdsNativeIdentityRoundTrip, OrdinaryNonPlainSingleDriverSyncCallbackPreservesIdentity)
{
    ASSERT_TRUE(PrintProvenance());
    ASSERT_NO_FATAL_FAILURE(EnableExactTrace());

    const uint32_t domainId = 100U + static_cast<uint32_t>(getpid() % 100);
    const std::string unique = UniqueSuffix();
    const std::string ibmwTopic = "identity_callback_" + unique;
    const auto* typeSupport = GenericMsgTypeSupport();
    ASSERT_NE(typeSupport, nullptr);
    const std::string msgType = MsgTypeName(typeSupport);
    const std::string ddsTopic = NativeDdsTopic(ibmwTopic, msgType);

    DdsBus bus(domainId, "ibmw_identity_driver_" + unique);
    bus.Initialize();
    DdsTransportDriver driver(bus);
    InitializeSyncSubscriber(driver, ibmwTopic);

    DdsOnlyDispatcher harness(driver);
    CallbackRecorder recorder;
    ibmw::transport::MessageCallback callback = recorder.MakeCallback();
    uint64_t callbackRegistrationId = 0;
    ASSERT_NO_FATAL_FAILURE(
        RegisterIdentityHandler(harness, ibmwTopic, typeSupport, msgType, callback, callbackRegistrationId));
    harness.dispatcher.Start();

    ASSERT_FALSE(IsPlain(MakeTypeSupport()));
    auto* writer = driver.GetDataWriter(ddsTopic);
    ASSERT_NE(writer, nullptr);
    auto oneMatch = [&driver, &ddsTopic] { return driver.GetPublicationMatchedCount(ddsTopic) == 1; };
    ASSERT_TRUE(WaitUntil(oneMatch, 5s)) << "driver writer did not match the driver reader";

    ibmw::dds::GenericMsg sent;
    FillUniqueSample(sent);
    SendWithFakeClock(harness, ibmwTopic, msgType, sent);

    ASSERT_TRUE(recorder.WaitForOne()) << "driver callback did not complete before timeout";
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(recorder.callbackCount.load(std::memory_order_relaxed), 1U);
    ExpectSameSample(recorder.callbackPayload, sent);

    comm_trace::SetExactEnabledForTest(false);
    const auto* stageQuery = ibmw_dds_comm_trace_query_v1();
    ASSERT_NE(stageQuery, nullptr);
    const std::vector<comm_trace::Event> stageEvents = DrainStageEvents(*stageQuery);
    ASSERT_EQ(stageEvents.size(), 3U);
    StageEvents stages;
    ASSERT_NO_FATAL_FAILURE(FindStageEvents(stageEvents, stages));
    ExpectStageEvents(stageEvents, stages, writer);

    const comm_trace::ExactQuery* exactQuery = comm_trace::ExactQueryInternal();
    ASSERT_NE(exactQuery, nullptr);
    ASSERT_NO_FATAL_FAILURE(ExpectOneCallbackSpan(*exactQuery, callbackRegistrationId, stages));
    ExpectNothingLost(stageQuery, exactQuery);

    harness.dispatcher.Shutdown();
    bus.Shutdown();
    comm_trace::Shutdown();
}
#endif

} // namespace
} // namespace ibmw::extensions::dds_extension
