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

#include "dds_ext/internal/dds_comm_trace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <unistd.h>

#include <gtest/gtest.h>
#include <openssl/evp.h>

namespace ibmw::extensions::dds_extension::comm_trace {
void SetProducerAdmittedHookForTest(ProducerGateHookForTest hook) noexcept;

// Exact callback admission must keep allocation failure on its noexcept,
// fail-closed path.
static_assert(noexcept(ExactCallbackBegin()));

namespace {

constexpr uint64_t COUNTING_CLOCK_BASE_NS = 10;
constexpr uint8_t READER_GUID_SEED = 40;
constexpr size_t TEMP_PATH_BUFFER_SIZE = 64;
constexpr unsigned BITS_PER_BYTE = 8;
constexpr size_t SHA256_SIZE = 32;
constexpr uint16_t FULL_SAMPLING_PERMYRIAD = 10000;
// Records exported per segment by the managed worker.
constexpr uint32_t EXPORT_BATCH_CAPACITY = 1024;

// Exact-callback test record; the values are checked after the round trip.
constexpr uint64_t EXACT_START_NS = 10;
constexpr uint64_t EXACT_END_NS = 20;
constexpr uint32_t EXACT_DELIVERY_SEQUENCE = 77;
constexpr uint64_t EXACT_REGISTRATION_ID = 73;

// Stage-only segment (.ibct) layout.
constexpr size_t STAGE_HEADER_SIZE = 256;
constexpr size_t STAGE_VERSION_OFFSET = 8;
constexpr size_t STAGE_HEADER_SIZE_OFFSET = 10;
constexpr size_t STAGE_RECORD_SIZE_OFFSET = 14;
constexpr size_t STAGE_ENDIAN_OFFSET = 16;
constexpr size_t STAGE_PADDING_OFFSET = 17;
constexpr size_t STAGE_STREAM_ID_OFFSET = 24;
constexpr size_t STAGE_META_SHA_OFFSET = 40;
constexpr size_t STAGE_FIRST_ORDINAL_OFFSET = 88;
constexpr size_t STAGE_RECORD_COUNT_OFFSET = 96;
constexpr size_t STAGE_PAYLOAD_SHA_OFFSET = 136;
constexpr size_t STAGE_MODE_OFFSET = 168;
constexpr size_t STAGE_SAMPLING_ALGORITHM_OFFSET = 169;
constexpr size_t STAGE_SAMPLING_PERMYRIAD_OFFSET = 170;
constexpr size_t STAGE_RESERVED_OFFSET = 172;

// Exact-callback file (.ibce) layout.
constexpr size_t EXACT_HEADER_SIZE = 160;
constexpr size_t EXACT_RECORD_SIZE_OFFSET = 12;
constexpr size_t EXACT_RECORD_COUNT_OFFSET = 80;
constexpr size_t EXACT_DROPPED_OFFSET = 88;
constexpr size_t EXACT_INVALID_IDENTITY_OFFSET = 96;
constexpr size_t EXACT_MISSING_REGISTRATION_OFFSET = 104;
constexpr size_t EXACT_UNSUPPORTED_ASYNC_OFFSET = 112;
constexpr size_t EXACT_UNSUPPORTED_MULTI_HANDLER_OFFSET = 120;

std::atomic<uint64_t> clock_calls{0};
std::atomic<bool> gate_hook_entered{false};
std::atomic<bool> gate_hook_release{false};
std::atomic<bool> admitted_gate_hook_entered{false};
std::atomic<bool> admitted_gate_hook_release{false};

uint64_t CountingClock() noexcept
{
    return clock_calls.fetch_add(1, std::memory_order_relaxed) + COUNTING_CLOCK_BASE_NS;
}

void BlockingGateHook() noexcept
{
    gate_hook_entered.store(true, std::memory_order_release);
    while (!gate_hook_release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void BlockingAdmittedGateHook() noexcept
{
    admitted_gate_hook_entered.store(true, std::memory_order_release);
    while (!admitted_gate_hook_release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

Guid KnownGuid(uint8_t seed)
{
    Guid guid = Guid::unknown();
    constexpr size_t guidPrefixSize = sizeof(guid.guidPrefix.value);
    for (size_t i = 0; i < guidPrefixSize; ++i) {
        guid.guidPrefix.value[i] = seed + i;
    }
    for (size_t i = 0; i < sizeof(guid.entityId.value); ++i) {
        guid.entityId.value[i] = seed + guidPrefixSize + i;
    }
    return guid;
}

SampleIdentity Identity(uint8_t seed, int32_t high, uint32_t low)
{
    SampleIdentity identity;
    identity.writer_guid() = KnownGuid(seed);
    identity.sequence_number(fastdds_compat::rtps::SequenceNumber_t(high, low));
    return identity;
}

SampleKey Key(uint32_t sequence)
{
    SampleKey key{};
    CopyGuid(KnownGuid(1), key.writer_guid);
    key.sequence_high = 0;
    key.sequence_low = sequence;
    return key;
}

DeliveryKey Delivery(uint32_t sequence)
{
    DeliveryKey key{};
    key.sample = Key(sequence);
    CopyGuid(KnownGuid(READER_GUID_SEED), key.reader_guid);
    return key;
}

class TempDirectory final {
public:
    TempDirectory()
    {
        std::array<char, TEMP_PATH_BUFFER_SIZE> pattern{};
        constexpr std::string_view TEMP_DIR_PATTERN = "/tmp/ibmw-dds-trace-XXXXXX";
        static_assert(TEMP_DIR_PATTERN.size() < TEMP_PATH_BUFFER_SIZE);
        std::copy(TEMP_DIR_PATTERN.begin(), TEMP_DIR_PATTERN.end(), pattern.begin());
        path_ = mkdtemp(pattern.data());
        fd_ = open(path_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    ~TempDirectory()
    {
        if (fd_ >= 0) {
            close(fd_);
        }
        std::filesystem::remove_all(path_);
    }
    int Fd() const { return fd_; }
    const std::string& Path() const { return path_; }

private:
    std::string path_;
    int fd_ = -1;
};

void SetManagedEnvironment(const TempDirectory& directory, const char* pathId = "dds-path")
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "managed", 1);
    const std::string fd = std::to_string(directory.Fd());
    setenv("MW_PERF_COMM_TRACE_DIR_FD", fd.c_str(), 1);
    setenv("MW_PERF_RUN_ID", "run-1", 1);
    setenv("MW_PERF_CAPABILITY_ID", "dds-stage-only", 1);
    setenv("MW_PERF_PATH_ID", pathId, 1);
    setenv("MW_PERF_DEPLOYMENT_MODE", "managed", 1);
    setenv("MW_PERF_TOPOLOGY_GENERATION", "generation-7", 1);
    setenv("MW_PERF_TOPOLOGY_SHA256", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 1);
}

void ClearTraceEnvironment()
{
    unsetenv("IBMW_COMM_TRACE");
    unsetenv("IBMW_COMM_TRACE_SINK");
    unsetenv("MW_PERF_COMM_TRACE_DIR_FD");
    unsetenv("MW_PERF_RUN_ID");
    unsetenv("MW_PERF_CAPABILITY_ID");
    unsetenv("MW_PERF_PATH_ID");
    unsetenv("MW_PERF_DEPLOYMENT_MODE");
    unsetenv("MW_PERF_TOPOLOGY_GENERATION");
    unsetenv("MW_PERF_TOPOLOGY_SHA256");
    unsetenv("MW_PERF_EXACT_REQUIRED");
}

std::vector<std::string> Files(const std::string& path)
{
    std::vector<std::string> result;
    for (const auto& entry : std::filesystem::directory_iterator(path)) {
        result.push_back(entry.path().filename().string());
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<uint8_t> ReadFile(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(input), {});
}

bool EndsWith(const std::string& value, const char* suffix)
{
    const size_t suffixSize = std::strlen(suffix);
    return value.size() >= suffixSize && value.compare(value.size() - suffixSize, suffixSize, suffix) == 0;
}

uint64_t GetLe64(const uint8_t* data)
{
    uint64_t value = 0;
    for (size_t i = 0; i < sizeof(value); ++i) {
        value |= static_cast<uint64_t>(data[i]) << (i * BITS_PER_BYTE);
    }
    return value;
}

uint16_t GetLe16(const uint8_t* data)
{
    return static_cast<uint16_t>(data[0]) | static_cast<uint16_t>(data[1]) << BITS_PER_BYTE;
}

size_t JsonKeyCount(const std::string& json)
{
    constexpr std::string_view keyEnd = "\":";
    size_t count = 0;
    for (size_t position = 0; (position = json.find(keyEnd, position)) != std::string::npos;
         position += keyEnd.size()) {
        ++count;
    }
    return count;
}

std::array<uint8_t, SHA256_SIZE> Digest(const uint8_t* data, size_t size)
{
    std::array<uint8_t, SHA256_SIZE> result{};
    unsigned int outputSize = 0;
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    EXPECT_NE(context, nullptr);
    EXPECT_EQ(EVP_DigestInit_ex(context, EVP_sha256(), nullptr), 1);
    EXPECT_EQ(EVP_DigestUpdate(context, data, size), 1);
    EXPECT_EQ(EVP_DigestFinal_ex(context, result.data(), &outputSize), 1);
    EXPECT_EQ(outputSize, result.size());
    EVP_MD_CTX_free(context);
    return result;
}

void RunBlockedExactCallback(std::atomic<bool>& callbackUpdated, std::atomic<bool>& callbackRelease)
{
    ASSERT_TRUE(ExactCallbackBegin());
    ExactSubmitCallback(EXACT_START_NS, EXACT_END_NS, Delivery(EXACT_DELIVERY_SEQUENCE), EXACT_REGISTRATION_ID);
    ExactInvalidIdentity();
    ExactMissingRegistration();
    ExactUnsupportedAsync();
    ExactUnsupportedMultiHandler();
    callbackUpdated.store(true, std::memory_order_release);
    while (!callbackRelease.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    ExactCallbackEnd();
}

void ExpectSynchronousCallbackSeal(const std::string& sealJson)
{
    EXPECT_NE(sealJson.find("\"record_count\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"invalid_identity\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"missing_registration\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"unsupported_async\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"unsupported_multi_handler\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"pending\":0"), std::string::npos);
}

void ExpectManagedMeta(const std::string& metaJson)
{
    EXPECT_EQ(JsonKeyCount(metaJson), 14U);
    EXPECT_NE(metaJson.find("\"schema\":\"mw_perf.dds_comm_trace.meta.v1\""), std::string::npos);
    EXPECT_NE(metaJson.find("\"run_id\":\"run-1\""), std::string::npos);
    EXPECT_NE(metaJson.find("\"deployment_mode\":\"managed\""), std::string::npos);
    EXPECT_NE(metaJson.find("\"topology_generation\":\"generation-7\""), std::string::npos);
    EXPECT_NE(metaJson.find("\"trace_mode\":\"full\""), std::string::npos);
    EXPECT_NE(metaJson.find("\"sampling_algorithm\":0"), std::string::npos);
    EXPECT_NE(metaJson.find("\"sampling_permyriad\":10000"), std::string::npos);
    EXPECT_EQ(metaJson.find("\"event_schema\""), std::string::npos);
    EXPECT_EQ(metaJson.find("\"runtime_changed\""), std::string::npos);
}

void ExpectStageSegment(const std::vector<uint8_t>& bytes, const std::array<uint8_t, SHA256_SIZE>& expectedMetaSha,
                        uint64_t expectedOrdinal, uint64_t& records)
{
    ASSERT_GE(bytes.size(), STAGE_HEADER_SIZE);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(bytes.data()), 7), "IBMWDCT");
    EXPECT_EQ(bytes[STAGE_VERSION_OFFSET], 1U);
    EXPECT_EQ(GetLe16(bytes.data() + STAGE_HEADER_SIZE_OFFSET), STAGE_HEADER_SIZE);
    EXPECT_EQ(bytes[STAGE_RECORD_SIZE_OFFSET], sizeof(Event));
    EXPECT_EQ(bytes[STAGE_ENDIAN_OFFSET], 1U);
    EXPECT_TRUE(std::all_of(bytes.begin() + STAGE_PADDING_OFFSET, bytes.begin() + STAGE_STREAM_ID_OFFSET,
                            [](uint8_t value) { return value == 0; }));
    EXPECT_TRUE(std::equal(expectedMetaSha.begin(), expectedMetaSha.end(), bytes.begin() + STAGE_META_SHA_OFFSET));
    EXPECT_EQ(GetLe64(bytes.data() + STAGE_FIRST_ORDINAL_OFFSET), expectedOrdinal);
    records = GetLe64(bytes.data() + STAGE_RECORD_COUNT_OFFSET);
    EXPECT_LE(records, EXPORT_BATCH_CAPACITY);
    EXPECT_EQ(bytes.size(), STAGE_HEADER_SIZE + records * sizeof(Event));
    const auto expectedPayloadSha = Digest(bytes.data() + STAGE_HEADER_SIZE, records * sizeof(Event));
    EXPECT_TRUE(
        std::equal(expectedPayloadSha.begin(), expectedPayloadSha.end(), bytes.begin() + STAGE_PAYLOAD_SHA_OFFSET));
    EXPECT_EQ(bytes[STAGE_MODE_OFFSET], static_cast<uint8_t>(RuntimeMode::full));
    EXPECT_EQ(bytes[STAGE_SAMPLING_ALGORITHM_OFFSET], 0U);
    EXPECT_EQ(GetLe16(bytes.data() + STAGE_SAMPLING_PERMYRIAD_OFFSET), FULL_SAMPLING_PERMYRIAD);
    EXPECT_TRUE(std::all_of(bytes.begin() + STAGE_RESERVED_OFFSET, bytes.begin() + STAGE_HEADER_SIZE,
                            [](uint8_t value) { return value == 0; }));
    for (uint64_t record = 0; record < records; ++record) {
        const uint8_t* event = bytes.data() + STAGE_HEADER_SIZE + record * sizeof(Event);
        const uint8_t* readerGuid = event + offsetof(Event, reader_guid);
        EXPECT_TRUE(
            std::any_of(readerGuid, readerGuid + sizeof(Event::reader_guid), [](uint8_t value) { return value != 0; }));
        EXPECT_EQ(event[offsetof(Event, kind)], static_cast<uint8_t>(EventKind::dispatch));
        EXPECT_EQ(event[offsetof(Event, status)], 0U);
    }
}

void ExpectManagedSeal(const std::string& sealJson, size_t segmentCount)
{
    EXPECT_EQ(JsonKeyCount(sealJson), 23U);
    EXPECT_NE(sealJson.find("\"finalized\":true"), std::string::npos);
    EXPECT_NE(sealJson.find("\"segment_count\":" + std::to_string(segmentCount)), std::string::npos);
    EXPECT_NE(sealJson.find("\"record_count\":1025"), std::string::npos);
    EXPECT_NE(sealJson.find("\"exported\":1025"), std::string::npos);
    EXPECT_NE(sealJson.find("\"producer_pid\":"), std::string::npos);
    EXPECT_NE(sealJson.find("\"producer_start_time_ticks\":"), std::string::npos);
    EXPECT_EQ(sealJson.find("\"segments\""), std::string::npos);
    EXPECT_EQ(sealJson.find("\"exported_records\""), std::string::npos);
}

class DdsCommTraceTest : public testing::Test {
protected:
    void SetUp() override
    {
        ClearTraceEnvironment();
        ResetForTest();
        SetModeForTest(RuntimeMode::full);
    }
    void TearDown() override
    {
        ResetForTest();
        ClearTraceEnvironment();
    }
};

TEST_F(DdsCommTraceTest, EventLayoutAndKindsAreStable)
{
    EXPECT_EQ(sizeof(Event), 64U);
    EXPECT_EQ(alignof(Event), 8U);
    EXPECT_EQ(static_cast<uint8_t>(EventKind::publish_write), 1U);
    EXPECT_EQ(static_cast<uint8_t>(EventKind::take_receive), 2U);
    EXPECT_EQ(static_cast<uint8_t>(EventKind::dispatch), 3U);
}

TEST_F(DdsCommTraceTest, PublishWriteAdmissionRequiresEnvelopeInExactMode)
{
    SetExactEnabledForTest(true);
    EXPECT_FALSE(ShouldEmitPublishWrite(false));
    EXPECT_TRUE(ShouldEmitPublishWrite(true));

    SetExactEnabledForTest(false);
    EXPECT_TRUE(ShouldEmitPublishWrite(false));
}

TEST_F(DdsCommTraceTest, MakeEventDefaultsToSuccessAndPreservesFailureStatus)
{
    const Event success = MakeEvent(1, 2, Key(1), 3, EventKind::dispatch);
    const Event failure = MakeEvent(1, 2, Key(2), 3, EventKind::dispatch, 1);
    EXPECT_EQ(success.status, 0U);
    EXPECT_EQ(failure.status, 1U);
    EXPECT_EQ(failure.kind, static_cast<uint8_t>(EventKind::dispatch));
}

TEST_F(DdsCommTraceTest, ExactQueryRoundTripsCallbackIdentity)
{
    SetExactEnabledForTest(true);
    const DeliveryKey delivery = Delivery(9);
    ExactSubmitCallback(EXACT_START_NS, EXACT_END_NS, delivery, EXACT_REGISTRATION_ID);
    ExactEvent event{};
    const ExactQuery* query = ExactQueryInternal();
    ASSERT_EQ(query->drain(&event, 1), 1U);
    EXPECT_EQ(event.start_timestamp_ns, EXACT_START_NS);
    EXPECT_EQ(event.end_timestamp_ns, EXACT_END_NS);
    EXPECT_EQ(event.callback_registration_id, EXACT_REGISTRATION_ID);
    EXPECT_EQ(event.kind, static_cast<uint8_t>(ExactEventKind::callback_span));
    EXPECT_EQ(query->snapshot().pending, 0U);
}

TEST_F(DdsCommTraceTest, ExactValidatorAccountingFailsClosed)
{
    SetExactEnabledForTest(true);
    ExactSubmitCallback(1, 2, Delivery(1), 0);
    ExactUnsupportedAsync();
    ExactUnsupportedMultiHandler();
    const ExactSnapshot snapshot = ExactQueryInternal()->snapshot();
    EXPECT_EQ(snapshot.pending, 0U);
    EXPECT_EQ(snapshot.missing_registration, 1U);
    EXPECT_EQ(snapshot.unsupported_async, 1U);
    EXPECT_EQ(snapshot.unsupported_multi_handler, 1U);
}

TEST_F(DdsCommTraceTest, GuidCopyAndIdentityValidationAreExplicit)
{
    constexpr uint8_t writerSeed = 7;
    constexpr uint8_t otherWriterSeed = 8;
    constexpr int32_t sequenceHigh = 2;
    constexpr uint32_t sequenceLow = 9;
    const Guid writer = KnownGuid(writerSeed);
    SampleKey key{};
    ASSERT_TRUE(MakeSampleKey(Identity(writerSeed, sequenceHigh, sequenceLow), &key));
    for (size_t i = 0; i < sizeof(key.writer_guid); ++i) {
        EXPECT_EQ(key.writer_guid[i], writerSeed + i);
    }
    EXPECT_EQ(key.sequence_high, sequenceHigh);
    EXPECT_EQ(key.sequence_low, sequenceLow);
    EXPECT_TRUE(WriterMatches(key, writer));
    EXPECT_FALSE(WriterMatches(key, KnownGuid(otherWriterSeed)));

    SampleKey unknownGuid{};
    unknownGuid.sequence_high = 0;
    unknownGuid.sequence_low = 1;
    EXPECT_FALSE(SampleKeyValid(unknownGuid));
    EXPECT_FALSE(MakeSampleKey(Identity(writerSeed, -1, 0), &key));

    DeliveryKey delivery{};
    EXPECT_TRUE(MakeDeliveryKey(Identity(writerSeed, 0, 1), KnownGuid(READER_GUID_SEED), &delivery));
    EXPECT_FALSE(MakeDeliveryKey(Identity(writerSeed, 0, 1), Guid::unknown(), &delivery));
}

TEST_F(DdsCommTraceTest, TopicHashIsFnv1a32)
{
    constexpr char value[] = "rt/chatter";
    EXPECT_EQ(TopicHash(value, sizeof(value) - 1), 0x76f1d565U);
    EXPECT_EQ(TopicHash("", 0), 2166136261U);
}

TEST_F(DdsCommTraceTest, SamplingUsesTheCompleteSampleKeyDeterministically)
{
    const SampleKey key = Key(123);
    EXPECT_EQ(ShouldSample(key), ShouldSample(key));
    bool guidChangesDecision = false;
    bool highChangesDecision = false;
    bool lowChangesDecision = false;
    for (uint32_t value = 1; value <= std::numeric_limits<uint8_t>::max(); ++value) {
        SampleKey changedGuid = key;
        changedGuid.writer_guid[sizeof(changedGuid.writer_guid) - 1] = static_cast<uint8_t>(value);
        guidChangesDecision |= ShouldSample(key) != ShouldSample(changedGuid);
        SampleKey changedHigh = key;
        changedHigh.sequence_high = static_cast<int32_t>(value);
        highChangesDecision |= ShouldSample(key) != ShouldSample(changedHigh);
        SampleKey changedLow = key;
        changedLow.sequence_low = value;
        lowChangesDecision |= ShouldSample(key) != ShouldSample(changedLow);
    }
    EXPECT_TRUE(guidChangesDecision);
    EXPECT_TRUE(highChangesDecision);
    EXPECT_TRUE(lowChangesDecision);
}

TEST_F(DdsCommTraceTest, RuntimeOffGuardDoesNotReadClockOrTouchRing)
{
    clock_calls.store(0, std::memory_order_relaxed);
    SetClockForTest(&CountingClock);
    SetModeForTest(RuntimeMode::off);
    if (Active()) {
        Submit(MakeEvent(NowNs(), NowNs(), Key(1), 0, EventKind::publish_write));
    }
    InvalidIdentity();
    UnsupportedAsync();
    EXPECT_EQ(clock_calls.load(std::memory_order_relaxed), 0U);
    const SnapshotV1 snapshot = ibmw_dds_comm_trace_query_v1()->snapshot();
    EXPECT_EQ(snapshot.pending, 0U);
    EXPECT_EQ(snapshot.invalid_identity, 0U);
    EXPECT_EQ(snapshot.unsupported_async, 0U);
}

TEST_F(DdsCommTraceTest, MpscProducersDrainEveryCommittedRecord)
{
    constexpr size_t kProducers = 8;
    constexpr size_t kPerProducer = 300;
    constexpr uint32_t topicHash = 7;
    std::vector<std::thread> producers;
    for (size_t producer = 0; producer < kProducers; ++producer) {
        producers.emplace_back([producer] {
            for (size_t i = 0; i < kPerProducer; ++i) {
                const uint32_t sequence = static_cast<uint32_t>(producer * kPerProducer + i + 1);
                Submit(MakeEvent(sequence, sequence + 1, Key(sequence), topicHash, EventKind::publish_write));
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }

    std::vector<Event> events(kProducers * kPerProducer);
    const auto* api = ibmw_dds_comm_trace_query_v1();
    ASSERT_EQ(api->drain(events.data(), events.size()), events.size());
    EXPECT_EQ(api->snapshot().pending, 0U);
    std::sort(events.begin(), events.end(),
              [](const Event& lhs, const Event& rhs) { return lhs.sequence_low < rhs.sequence_low; });
    for (size_t i = 0; i < events.size(); ++i) {
        EXPECT_EQ(events[i].sequence_low, i + 1);
    }
}

TEST_F(DdsCommTraceTest, FullRingDropsWholeRecordAndSealRejectsProducer)
{
    for (size_t i = 0; i < kRingCapacity; ++i) {
        Submit(MakeEvent(i, i + 1, Key(i + 1), 0, EventKind::take_receive));
    }
    constexpr uint32_t overflowSequence = 9999;
    constexpr uint32_t sealedSequence = 10000;
    Submit(MakeEvent(0, 1, Key(overflowSequence), 0, EventKind::take_receive));
    auto snapshot = ibmw_dds_comm_trace_query_v1()->snapshot();
    EXPECT_EQ(snapshot.pending, kRingCapacity);
    EXPECT_EQ(snapshot.dropped, 1U);

    ibmw_dds_comm_trace_query_v1()->seal();
    Submit(MakeEvent(0, 1, Key(sealedSequence), 0, EventKind::take_receive));
    snapshot = ibmw_dds_comm_trace_query_v1()->snapshot();
    EXPECT_TRUE(snapshot.sealed);
    EXPECT_EQ(snapshot.dropped, 1U);
    EXPECT_EQ(snapshot.active_producers, 0U);

    std::vector<Event> events(kRingCapacity);
    EXPECT_EQ(ibmw_dds_comm_trace_query_v1()->drain(events.data(), events.size()), kRingCapacity);
    const SnapshotV1 finalized = ibmw_dds_comm_trace_query_v1()->snapshot();
    EXPECT_TRUE(finalized.sealed);
    EXPECT_EQ(finalized.active_producers, 0U);
    EXPECT_EQ(finalized.pending, 0U);
    EXPECT_EQ(finalized.dropped, 1U);
}

TEST_F(DdsCommTraceTest, InitializeAndShutdownAreIdempotent)
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    const QueryV1* api = ibmw_dds_comm_trace_query_v1();
    api->initialize();
    api->initialize();
    EXPECT_FALSE(api->snapshot().sealed);

    Shutdown();
    EXPECT_FALSE(api->snapshot().sealed);
    Shutdown();
    EXPECT_TRUE(api->snapshot().sealed);
}

TEST_F(DdsCommTraceTest, ShutdownClosesGateBeforePreEntrySubmitCanPersistAccounting)
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    ASSERT_TRUE(Initialize());
    const SnapshotV2 before = ibmw_dds_comm_trace_query_v2()->snapshot();
    gate_hook_entered.store(false);
    gate_hook_release.store(false);
    SetProducerGateHookForTest(&BlockingGateHook);
    std::thread producer([] { Submit(MakeEvent(1, 2, Key(1), 0, EventKind::publish_write)); });
    while (!gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Shutdown();
    gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    SetProducerGateHookForTest(nullptr);
    const SnapshotV2 after = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(after.eligible, before.eligible);
    EXPECT_EQ(after.sampled_out, before.sampled_out);
    EXPECT_EQ(after.accepted, before.accepted);
    EXPECT_EQ(after.dropped, before.dropped);
    EXPECT_EQ(after.pending, before.pending);
    EXPECT_EQ(after.active_producers, 0U);
}

TEST_F(DdsCommTraceTest, SnapshotSealOrderingIncludesPausedAdmittedProducer)
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    ASSERT_TRUE(Initialize());
    admitted_gate_hook_entered.store(false);
    admitted_gate_hook_release.store(false);
    SetProducerAdmittedHookForTest(&BlockingAdmittedGateHook);
    std::thread producer([] { Submit(MakeEvent(1, 2, Key(1), 0, EventKind::publish_write)); });
    while (!admitted_gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    const QueryV1* api1 = ibmw_dds_comm_trace_query_v1();
    const QueryV2* api2 = ibmw_dds_comm_trace_query_v2();
    api1->seal();
    const SnapshotV1 snapshot1 = api1->snapshot();
    const SnapshotV2 snapshot2 = api2->snapshot();
    EXPECT_TRUE(snapshot1.sealed);
    EXPECT_EQ(snapshot1.active_producers, 1U);
    EXPECT_TRUE(snapshot2.sealed);
    EXPECT_EQ(snapshot2.active_producers, 1U);

    admitted_gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    SetProducerAdmittedHookForTest(nullptr);
    EXPECT_EQ(api1->snapshot().active_producers, 0U);
}

TEST_F(DdsCommTraceTest, ShutdownClosesGateBeforePreEntryInvalidIdentityCanIncrement)
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    ASSERT_TRUE(Initialize());
    const SnapshotV2 before = ibmw_dds_comm_trace_query_v2()->snapshot();
    gate_hook_entered.store(false);
    gate_hook_release.store(false);
    SetProducerGateHookForTest(&BlockingGateHook);
    std::thread producer([] { InvalidIdentity(); });
    while (!gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Shutdown();
    gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    SetProducerGateHookForTest(nullptr);
    const SnapshotV2 after = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(after.invalid_identity, before.invalid_identity);
    EXPECT_EQ(after.active_producers, 0U);
}

TEST_F(DdsCommTraceTest, ShutdownClosesGateBeforePreEntryUnsupportedAsyncCanIncrement)
{
    setenv("IBMW_COMM_TRACE", "full", 1);
    setenv("IBMW_COMM_TRACE_SINK", "none", 1);
    ASSERT_TRUE(Initialize());
    const SnapshotV2 before = ibmw_dds_comm_trace_query_v2()->snapshot();
    gate_hook_entered.store(false);
    gate_hook_release.store(false);
    SetProducerGateHookForTest(&BlockingGateHook);
    std::thread producer([] { UnsupportedAsync(); });
    while (!gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Shutdown();
    gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    SetProducerGateHookForTest(nullptr);
    const SnapshotV2 after = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(after.unsupported_async, before.unsupported_async);
    EXPECT_EQ(after.active_producers, 0U);
}

TEST_F(DdsCommTraceTest, ShutdownClosesGateBeforePreEntryExactSubmitCanPersist)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    setenv("MW_PERF_CAPABILITY_ID", kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    ASSERT_TRUE(Initialize());
    const ExactSnapshot before = ExactQueryInternal()->snapshot();
    gate_hook_entered.store(false);
    gate_hook_release.store(false);
    SetProducerGateHookForTest(&BlockingGateHook);
    std::thread producer([] { ExactSubmitCallback(1, 2, Delivery(1), 73); });
    while (!gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Shutdown();
    gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    SetProducerGateHookForTest(nullptr);
    const ExactSnapshot after = ExactQueryInternal()->snapshot();
    EXPECT_EQ(after.pending, before.pending);
    EXPECT_EQ(after.dropped, before.dropped);
    EXPECT_EQ(after.invalid_identity, before.invalid_identity);
}

TEST_F(DdsCommTraceTest, ShutdownWaitsForAdmittedExactSubmitBeforeExport)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    setenv("MW_PERF_CAPABILITY_ID", kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    ASSERT_TRUE(Initialize());
    ExactSubmitCallback(EXACT_START_NS, EXACT_END_NS, Delivery(EXACT_DELIVERY_SEQUENCE), EXACT_REGISTRATION_ID);
    admitted_gate_hook_entered.store(false);
    admitted_gate_hook_release.store(false);
    SetProducerAdmittedHookForTest(&BlockingAdmittedGateHook);
    std::thread producer([] { ExactSubmitCallback(30, 40, Delivery(78), 74); });
    while (!admitted_gate_hook_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::thread finalizer([] { Shutdown(); });
    while (!ibmw_dds_comm_trace_query_v1()->snapshot().sealed) {
        std::this_thread::yield();
    }
    EXPECT_EQ(ExactQueryInternal()->snapshot().pending, 1U);
    admitted_gate_hook_release.store(true, std::memory_order_release);
    producer.join();
    finalizer.join();
    SetProducerAdmittedHookForTest(nullptr);

    const auto files = Files(directory.Path());
    const auto stream =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".ibce"); });
    ASSERT_NE(stream, files.end());
    const auto bytes = ReadFile(directory.Path() + "/" + *stream);
    ASSERT_EQ(bytes.size(), EXACT_HEADER_SIZE + sizeof(ExactEvent));
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_RECORD_COUNT_OFFSET), 1U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_DROPPED_OFFSET), 1U);
    const auto seal = std::find_if(files.begin(), files.end(),
                                   [](const std::string& name) { return EndsWith(name, ".exact.seal.json"); });
    ASSERT_NE(seal, files.end());
    const auto sealBytes = ReadFile(directory.Path() + "/" + *seal);
    EXPECT_NE(std::string(sealBytes.begin(), sealBytes.end()).find("\"finalized\":false"), std::string::npos);
}

TEST_F(DdsCommTraceTest, ShutdownWaitsForSynchronousExactCallbackBeforeCounterSeal)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    setenv("MW_PERF_CAPABILITY_ID", kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    ASSERT_TRUE(Initialize());

    std::atomic<bool> callbackUpdated{false};
    std::atomic<bool> callbackRelease{false};
    std::thread callback(
        [&callbackUpdated, &callbackRelease] { RunBlockedExactCallback(callbackUpdated, callbackRelease); });
    while (!callbackUpdated.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::thread finalizer([] { Shutdown(); });
    while (!ibmw_dds_comm_trace_query_v1()->snapshot().sealed) {
        std::this_thread::yield();
    }
    EXPECT_EQ(ibmw_dds_comm_trace_query_v1()->snapshot().active_producers, 1U);
    callbackRelease.store(true, std::memory_order_release);
    callback.join();
    finalizer.join();

    const auto files = Files(directory.Path());
    const auto stream =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".ibce"); });
    const auto seal = std::find_if(files.begin(), files.end(),
                                   [](const std::string& name) { return EndsWith(name, ".exact.seal.json"); });
    ASSERT_NE(stream, files.end());
    ASSERT_NE(seal, files.end());
    const auto bytes = ReadFile(directory.Path() + "/" + *stream);
    ASSERT_EQ(bytes.size(), EXACT_HEADER_SIZE + sizeof(ExactEvent));
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_RECORD_COUNT_OFFSET), 1U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_DROPPED_OFFSET), 0U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_INVALID_IDENTITY_OFFSET), 1U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_MISSING_REGISTRATION_OFFSET), 1U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_UNSUPPORTED_ASYNC_OFFSET), 1U);
    EXPECT_EQ(GetLe64(bytes.data() + EXACT_UNSUPPORTED_MULTI_HANDLER_OFFSET), 1U);
    const auto sealBytes = ReadFile(directory.Path() + "/" + *seal);
    ExpectSynchronousCallbackSeal(std::string(sealBytes.begin(), sealBytes.end()));
}

TEST_F(DdsCommTraceTest, QuerySealClosesGateAndStabilizesAllProducerAccounting)
{
    Submit(MakeEvent(1, 2, Key(1), 0, EventKind::publish_write));
    InvalidIdentity();
    UnsupportedAsync();
    const QueryV1* api = ibmw_dds_comm_trace_query_v1();
    api->seal();

    SnapshotV2 sealedSnapshot{};
    do {
        sealedSnapshot = ibmw_dds_comm_trace_query_v2()->snapshot();
    } while (sealedSnapshot.sealed == 0 || sealedSnapshot.active_producers != 0);

    Submit(MakeEvent(2, 3, Key(2), 0, EventKind::publish_write));
    InvalidIdentity();
    UnsupportedAsync();
    const SnapshotV2 after = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(after.dropped, sealedSnapshot.dropped);
    EXPECT_EQ(after.invalid_identity, sealedSnapshot.invalid_identity);
    EXPECT_EQ(after.unsupported_async, sealedSnapshot.unsupported_async);
    EXPECT_EQ(after.pending, sealedSnapshot.pending);
    EXPECT_EQ(after.eligible, sealedSnapshot.eligible);
    EXPECT_EQ(after.sampled_out, sealedSnapshot.sampled_out);
    EXPECT_EQ(after.accepted, sealedSnapshot.accepted);
    EXPECT_EQ(after.active_producers, 0U);
}

TEST_F(DdsCommTraceTest, ManagedRequestSealClosesGateAndLeavesShutdownToOwner)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    const QueryV2* api = ibmw_dds_comm_trace_query_v2();
    api->request_seal();
    const SnapshotV2 sealedSnapshot = api->snapshot();
    ASSERT_TRUE(sealedSnapshot.sealed);
    EXPECT_TRUE(sealedSnapshot.managed);
    EXPECT_EQ(sealedSnapshot.owners, 1U);
    const auto filesBeforeShutdown = Files(directory.Path());
    EXPECT_TRUE(std::none_of(filesBeforeShutdown.begin(), filesBeforeShutdown.end(),
                             [](const std::string& name) { return EndsWith(name, ".seal.json"); }));

    InvalidIdentity();
    UnsupportedAsync();
    const SnapshotV2 after = api->snapshot();
    EXPECT_EQ(after.invalid_identity, sealedSnapshot.invalid_identity);
    EXPECT_EQ(after.unsupported_async, sealedSnapshot.unsupported_async);

    Shutdown();
    EXPECT_EQ(api->snapshot().owners, 0U);
    const auto files = Files(directory.Path());
    EXPECT_TRUE(
        std::any_of(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".seal.json"); }));
}

TEST_F(DdsCommTraceTest, SampledAccountingUsesOneDecisionForEveryStage)
{
    SetModeForTest(RuntimeMode::sampled);
    const SampleKey key = Key(1234);
    Submit(MakeEvent(1, 2, key, 1, EventKind::publish_write));
    Submit(MakeEvent(2, 3, key, 1, EventKind::take_receive));
    Submit(MakeEvent(3, 4, key, 1, EventKind::dispatch));
    const SnapshotV2 snapshot = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(snapshot.eligible, 3U);
    if (ShouldSample(key)) {
        EXPECT_EQ(snapshot.accepted, 3U);
        EXPECT_EQ(snapshot.sampled_out, 0U);
    } else {
        EXPECT_EQ(snapshot.accepted, 0U);
        EXPECT_EQ(snapshot.sampled_out, 3U);
    }
}

TEST_F(DdsCommTraceTest, ManagedExporterBindsMetaHeaderPayloadAndSeal)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    // One record more than a segment holds, so the export spans two segments.
    for (uint32_t i = 1; i <= EXPORT_BATCH_CAPACITY + 1; ++i) {
        Submit(MakeEvent(i, i + 1, Delivery(i), 0x11223344U, EventKind::dispatch));
    }
    Shutdown();

    const auto files = Files(directory.Path());
    const auto metaIt =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".meta.json"); });
    const auto sealIt =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".seal.json"); });
    ASSERT_NE(metaIt, files.end());
    ASSERT_NE(sealIt, files.end());
    const auto meta = ReadFile(directory.Path() + "/" + *metaIt);
    const std::string metaJson(meta.begin(), meta.end());
    ExpectManagedMeta(metaJson);

    uint64_t expectedOrdinal = 0;
    size_t segmentCount = 0;
    const auto expectedMetaSha = Digest(meta.data(), meta.size());
    for (const auto& name : files) {
        if (!EndsWith(name, ".ibct")) {
            continue;
        }
        const auto bytes = ReadFile(directory.Path() + "/" + name);
        uint64_t records = 0;
        ASSERT_NO_FATAL_FAILURE(ExpectStageSegment(bytes, expectedMetaSha, expectedOrdinal, records));
        expectedOrdinal += records;
        ++segmentCount;
    }
    EXPECT_EQ(expectedOrdinal, 1025U);
    EXPECT_GE(segmentCount, 2U);
    const auto seal = ReadFile(directory.Path() + "/" + *sealIt);
    const std::string sealJson(seal.begin(), seal.end());
    ExpectManagedSeal(sealJson, segmentCount);
    EXPECT_TRUE(
        std::none_of(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".part"); }));
}

TEST_F(DdsCommTraceTest, ManagedExactExporterRoundTripsIndependentArtifact)
{
    TempDirectory directory;
    ASSERT_GE(directory.Fd(), 0);
    SetManagedEnvironment(directory);
    setenv("MW_PERF_CAPABILITY_ID", kExactCapabilityId, 1);
    setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    ASSERT_TRUE(Initialize());
    ExactSubmitCallback(EXACT_START_NS, EXACT_END_NS, Delivery(EXACT_DELIVERY_SEQUENCE), EXACT_REGISTRATION_ID);
    Submit(MakeEvent(EXACT_START_NS, EXACT_END_NS, Delivery(EXACT_DELIVERY_SEQUENCE), 1, EventKind::dispatch));
    Shutdown();

    const auto files = Files(directory.Path());
    const auto exactMeta = std::find_if(files.begin(), files.end(),
                                        [](const std::string& name) { return EndsWith(name, ".exact.meta.json"); });
    const auto exactStream =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".ibce"); });
    const auto exactSeal = std::find_if(files.begin(), files.end(),
                                        [](const std::string& name) { return EndsWith(name, ".exact.seal.json"); });
    ASSERT_NE(exactMeta, files.end());
    ASSERT_NE(exactStream, files.end());
    ASSERT_NE(exactSeal, files.end());
    EXPECT_TRUE(
        std::any_of(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".ibct"); }));
    const auto stream = ReadFile(directory.Path() + "/" + *exactStream);
    ASSERT_EQ(stream.size(), EXACT_HEADER_SIZE + sizeof(ExactEvent));
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(stream.data()), 7), "IBMWDCE");
    EXPECT_EQ(GetLe16(stream.data() + EXACT_RECORD_SIZE_OFFSET), sizeof(ExactEvent));
    EXPECT_EQ(GetLe64(stream.data() + EXACT_RECORD_COUNT_OFFSET), 1U);
    const auto seal = ReadFile(directory.Path() + "/" + *exactSeal);
    const std::string sealJson(seal.begin(), seal.end());
    EXPECT_NE(sealJson.find("\"finalized\":true"), std::string::npos);
    EXPECT_NE(sealJson.find("\"record_count\":1"), std::string::npos);
    EXPECT_NE(sealJson.find("\"dropped\":0"), std::string::npos);
}

TEST_F(DdsCommTraceTest, TwoOwnersAndBindingConflictDoNotSealEarly)
{
    TempDirectory directory;
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    ASSERT_TRUE(Initialize());
    EXPECT_EQ(ibmw_dds_comm_trace_query_v2()->snapshot().owners, 2U);
    setenv("MW_PERF_PATH_ID", "conflicting-path", 1);
    EXPECT_FALSE(Initialize());
    Shutdown();
    EXPECT_FALSE(ibmw_dds_comm_trace_query_v1()->snapshot().sealed);
    const auto beforeFinalRelease = Files(directory.Path());
    EXPECT_TRUE(std::none_of(beforeFinalRelease.begin(), beforeFinalRelease.end(),
                             [](const std::string& name) { return EndsWith(name, ".seal.json"); }));
    Shutdown();
    EXPECT_TRUE(ibmw_dds_comm_trace_query_v1()->snapshot().sealed);
}

TEST_F(DdsCommTraceTest, ManagedInitializeRestoresCloexecOnSourceDirectoryFd)
{
    TempDirectory directory;
    SetManagedEnvironment(directory);
    const int flags = fcntl(directory.Fd(), F_GETFD);
    ASSERT_GE(flags, 0);
    ASSERT_EQ(fcntl(directory.Fd(), F_SETFD, flags & ~FD_CLOEXEC), 0);
    ASSERT_TRUE(Initialize());
    EXPECT_NE(fcntl(directory.Fd(), F_GETFD) & FD_CLOEXEC, 0);
    Shutdown();
}

TEST_F(DdsCommTraceTest, WriterFailureLeavesPartAndProducesNoFalseFinalization)
{
    TempDirectory directory;
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    SetWriterFailureForTest(true);
    constexpr auto failedExportWait = std::chrono::milliseconds(20);
    Submit(MakeEvent(1, 2, Delivery(1), 0, EventKind::dispatch));
    std::this_thread::sleep_for(failedExportWait);
    SetWriterFailureForTest(false);
    Shutdown();
    const SnapshotV2 snapshot = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_TRUE(snapshot.io_error);
    EXPECT_EQ(snapshot.export_discarded, 1U);
    const auto files = Files(directory.Path());
    EXPECT_TRUE(
        std::any_of(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".part"); }));
    const auto sealIt =
        std::find_if(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".seal.json"); });
    ASSERT_NE(sealIt, files.end());
    const auto seal = ReadFile(directory.Path() + "/" + *sealIt);
    EXPECT_NE(std::string(seal.begin(), seal.end()).find("\"finalized\":false"), std::string::npos);
}

TEST_F(DdsCommTraceTest, DirectorySyncFailureRollsBackVisibleSeal)
{
    TempDirectory directory;
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    Submit(MakeEvent(1, 2, Delivery(1), 0, EventKind::dispatch));
    constexpr size_t maxExportPollAttempts = 100;
    for (size_t attempt = 0;
         attempt < maxExportPollAttempts && ibmw_dds_comm_trace_query_v2()->snapshot().exported == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(ibmw_dds_comm_trace_query_v2()->snapshot().exported, 1U);
    SetDirectorySyncFailureForTest(true);
    Shutdown();
    EXPECT_TRUE(ibmw_dds_comm_trace_query_v2()->snapshot().io_error);
    const auto files = Files(directory.Path());
    EXPECT_TRUE(
        std::none_of(files.begin(), files.end(), [](const std::string& name) { return EndsWith(name, ".seal.json"); }));
}

TEST_F(DdsCommTraceTest, ManagedWorkerContinuouslyDrainsWithoutRingOverflow)
{
    TempDirectory directory;
    SetManagedEnvironment(directory);
    ASSERT_TRUE(Initialize());
    constexpr uint32_t kRecords = 5000;
    constexpr uint32_t recordsPerPause = 100;
    for (uint32_t i = 1; i <= kRecords; ++i) {
        Submit(MakeEvent(i, i + 1, Key(i), 0, EventKind::take_receive));
        if (i % recordsPerPause == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    Shutdown();
    const SnapshotV2 snapshot = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(snapshot.dropped, 0U);
    EXPECT_EQ(snapshot.exported, kRecords);
    EXPECT_EQ(snapshot.pending, 0U);
}

TEST_F(DdsCommTraceTest, RuntimeOffIgnoresMalformedManagedBinding)
{
    SetModeForTest(RuntimeMode::off);
    setenv("IBMW_COMM_TRACE", "off", 1);
    setenv("IBMW_COMM_TRACE_SINK", "managed", 1);
    setenv("MW_PERF_COMM_TRACE_DIR_FD", "not-a-fd", 1);
    EXPECT_TRUE(Initialize());
    const SnapshotV2 snapshot = ibmw_dds_comm_trace_query_v2()->snapshot();
    EXPECT_EQ(snapshot.owners, 0U);
    EXPECT_FALSE(snapshot.managed);
}

TEST_F(DdsCommTraceTest, ConcurrentSealFinalizationProducesStableEvidence)
{
    constexpr size_t kRounds = 25;
    constexpr size_t kProducers = 8;
    constexpr size_t kPerProducer = 500;
    const QueryV1* api = ibmw_dds_comm_trace_query_v1();

    for (size_t round = 0; round < kRounds; ++round) {
        ResetForTest();
        SetModeForTest(RuntimeMode::full);
        std::atomic<bool> start{false};
        std::vector<std::thread> producers;
        for (size_t producer = 0; producer < kProducers; ++producer) {
            producers.emplace_back([&start, producer] {
                while (!start.load(std::memory_order_acquire)) {
                }
                for (size_t i = 0; i < kPerProducer; ++i) {
                    const uint32_t sequence = static_cast<uint32_t>(producer * kPerProducer + i + 1);
                    Submit(MakeEvent(sequence, sequence + 1, Key(sequence), 0, EventKind::take_receive));
                }
            });
        }
        std::thread sealer([&start, &api] {
            while (!start.load(std::memory_order_acquire)) {
            }
            api->seal();
        });
        start.store(true, std::memory_order_release);
        for (auto& producer : producers) {
            producer.join();
        }
        sealer.join();

        SnapshotV1 quiesced{};
        do {
            quiesced = api->snapshot();
        } while (quiesced.sealed == 0 || quiesced.active_producers != 0);

        constexpr size_t drainBatchSize = 256;
        std::array<Event, drainBatchSize> events{};
        while (api->drain(events.data(), events.size()) != 0) {
        }
        const SnapshotV1 finalized = api->snapshot();
        const SnapshotV1 stable = api->snapshot();
        EXPECT_NE(finalized.sealed, 0U);
        EXPECT_EQ(finalized.pending, 0U);
        EXPECT_EQ(finalized.active_producers, 0U);
        EXPECT_EQ(stable.pending, finalized.pending);
        EXPECT_EQ(stable.dropped, finalized.dropped);
        EXPECT_EQ(stable.invalid_identity, finalized.invalid_identity);
        EXPECT_EQ(stable.unsupported_async, finalized.unsupported_async);
    }
}

TEST_F(DdsCommTraceTest, ConcurrentDrainHasSingleConsumerIntegrity)
{
    constexpr size_t kCount = 1000;
    for (size_t i = 0; i < kCount; ++i) {
        Submit(MakeEvent(i, i + 1, Key(i + 1), 0, EventKind::dispatch));
    }
    std::vector<Event> left(kCount);
    std::vector<Event> right(kCount);
    std::atomic<bool> start{false};
    size_t leftCount = 0;
    size_t rightCount = 0;
    std::thread first([&start, &leftCount, &left] {
        while (!start.load(std::memory_order_acquire)) {
        }
        leftCount = ibmw_dds_comm_trace_query_v1()->drain(left.data(), left.size());
    });
    std::thread second([&start, &rightCount, &right] {
        while (!start.load(std::memory_order_acquire)) {
        }
        rightCount = ibmw_dds_comm_trace_query_v1()->drain(right.data(), right.size());
    });
    start.store(true, std::memory_order_release);
    first.join();
    second.join();
    EXPECT_EQ(leftCount + rightCount, kCount);
    EXPECT_EQ(ibmw_dds_comm_trace_query_v1()->snapshot().pending, 0U);
}

TEST_F(DdsCommTraceTest, QueryAbiAndCountersAreVersioned)
{
    const QueryV1* api = ibmw_dds_comm_trace_query_v1();
    ASSERT_NE(api, nullptr);
    EXPECT_EQ(api->abi_version, kAbiVersion);
    EXPECT_EQ(sizeof(QueryV1), 48U);
    EXPECT_EQ(api->struct_size, sizeof(QueryV1));
    EXPECT_EQ(api->reserved, 0U);
    ASSERT_NE(api->initialize, nullptr);
    ASSERT_NE(api->drain, nullptr);
    ASSERT_NE(api->snapshot, nullptr);
    ASSERT_NE(api->seal, nullptr);

    InvalidIdentity();
    UnsupportedAsync();
    const SnapshotV1 snapshot = api->snapshot();
    EXPECT_EQ(snapshot.abi_version, kAbiVersion);
    EXPECT_EQ(snapshot.struct_size, sizeof(SnapshotV1));
    EXPECT_EQ(snapshot.invalid_identity, 1U);
    EXPECT_EQ(snapshot.unsupported_async, 1U);
    EXPECT_EQ(snapshot.active_producers, 0U);

    const QueryV2* api2 = ibmw_dds_comm_trace_query_v2();
    ASSERT_NE(api2, nullptr);
    EXPECT_EQ(api2->abi_version, kAbiVersionV2);
    EXPECT_EQ(api2->struct_size, sizeof(QueryV2));
    EXPECT_EQ(api2->snapshot().struct_size, sizeof(SnapshotV2));
}

} // namespace
} // namespace ibmw::extensions::dds_extension::comm_trace
