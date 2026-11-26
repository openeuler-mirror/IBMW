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

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <mutex>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ibmw::extensions::dds_extension::comm_trace {
namespace {

static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<uint32_t>::is_always_lock_free);

constexpr size_t GUID_SIZE = 16;
constexpr size_t STREAM_ID_SIZE = 16;
constexpr size_t SHA256_SIZE = 32;
constexpr size_t HEX_CHARS_PER_BYTE = 2;
constexpr size_t SHA256_HEX_LENGTH = SHA256_SIZE * HEX_CHARS_PER_BYTE;
constexpr unsigned NIBBLE_BITS = 4;
constexpr uint8_t LOW_NIBBLE_MASK = 0x0F;
constexpr unsigned BITS_PER_BYTE = 8;
constexpr unsigned SEQUENCE_WORD_BITS = 32;
constexpr size_t MAX_SAFE_ID_LENGTH = 128;
constexpr size_t PROC_STAT_BUFFER_SIZE = 4096;
// Length of the ") " that closes the comm field in /proc/self/stat.
constexpr size_t PROC_STAT_COMM_END_LENGTH = 2;
constexpr uint16_t FULL_SAMPLING_PERMYRIAD = 10000;
constexpr uint16_t SAMPLED_SAMPLING_PERMYRIAD = 625;
constexpr size_t EXPORT_BATCH_CAPACITY = 1024;
constexpr auto WORKER_WAKEUP_PERIOD = std::chrono::milliseconds(10);
constexpr int SEGMENT_INDEX_WIDTH = 8;

// Common little-endian file header fields of .ibct and .ibce files.
constexpr uint16_t FILE_FORMAT_VERSION = 1;
constexpr uint8_t FILE_ENDIAN_LITTLE = 1;
constexpr size_t FILE_VERSION_OFFSET = 8;
constexpr size_t FILE_HEADER_SIZE_OFFSET = 10;

// Stage-only segment (.ibct): 256-byte header followed by 64-byte Event records.
constexpr size_t STAGE_HEADER_SIZE = 256;
constexpr uint16_t STAGE_EVENT_SCHEMA = 1;
constexpr size_t STAGE_EVENT_SCHEMA_OFFSET = 12;
constexpr size_t STAGE_RECORD_SIZE_OFFSET = 14;
constexpr size_t STAGE_ENDIAN_OFFSET = 16;
constexpr size_t STAGE_STREAM_ID_OFFSET = 24;
constexpr size_t STAGE_META_SHA_OFFSET = 40;
constexpr size_t STAGE_PID_OFFSET = 72;
constexpr size_t STAGE_SEGMENT_INDEX_OFFSET = 76;
constexpr size_t STAGE_START_TICKS_OFFSET = 80;
constexpr size_t STAGE_FIRST_ORDINAL_OFFSET = 88;
constexpr size_t STAGE_RECORD_COUNT_OFFSET = 96;
constexpr size_t STAGE_DROPPED_BEFORE_OFFSET = 104;
constexpr size_t STAGE_DROPPED_OFFSET = 112;
constexpr size_t STAGE_INVALID_IDENTITY_OFFSET = 120;
constexpr size_t STAGE_UNSUPPORTED_ASYNC_OFFSET = 128;
constexpr size_t STAGE_PAYLOAD_SHA_OFFSET = 136;
constexpr size_t STAGE_MODE_OFFSET = 168;
constexpr size_t STAGE_SAMPLING_ALGORITHM_OFFSET = 169;
constexpr size_t STAGE_SAMPLING_PERMYRIAD_OFFSET = 170;

// Exact-callback file (.ibce): 160-byte header followed by 72-byte ExactEvent records.
constexpr size_t EXACT_RECORD_SIZE_OFFSET = 12;
constexpr size_t EXACT_ENDIAN_OFFSET = 14;
constexpr size_t EXACT_STREAM_ID_OFFSET = 16;
constexpr size_t EXACT_META_SHA_OFFSET = 32;
constexpr size_t EXACT_PID_OFFSET = 64;
constexpr size_t EXACT_START_TICKS_OFFSET = 72;
constexpr size_t EXACT_RECORD_COUNT_OFFSET = 80;
constexpr size_t EXACT_DROPPED_OFFSET = 88;
constexpr size_t EXACT_INVALID_IDENTITY_OFFSET = 96;
constexpr size_t EXACT_MISSING_REGISTRATION_OFFSET = 104;
constexpr size_t EXACT_UNSUPPORTED_ASYNC_OFFSET = 112;
constexpr size_t EXACT_UNSUPPORTED_MULTI_HANDLER_OFFSET = 120;
constexpr size_t EXACT_PAYLOAD_SHA_OFFSET = 128;

struct Slot final {
    std::atomic<uint64_t> sequence{0};
    Event event{};
};

struct Binding final {
    std::string runId;
    std::string capabilityId;
    std::string pathId;
    std::string deploymentMode;
    std::string topologySha256;
    std::string topologyGeneration;
    RuntimeMode mode = RuntimeMode::off;

    bool operator==(const Binding& rhs) const
    {
        return runId == rhs.runId && capabilityId == rhs.capabilityId && pathId == rhs.pathId &&
               deploymentMode == rhs.deploymentMode && topologySha256 == rhs.topologySha256 &&
               topologyGeneration == rhs.topologyGeneration && mode == rhs.mode;
    }
};

std::array<Slot, kRingCapacity> g_slots;
std::atomic<uint64_t> g_enqueuePosition{0};
std::atomic<uint64_t> g_dequeuePosition{0};
std::atomic<uint64_t> g_droppedCount{0};
std::atomic<uint64_t> g_invalidIdentityCount{0};
std::atomic<uint64_t> g_unsupportedAsyncCount{0};
std::atomic<uint64_t> g_eligibleCount{0};
std::atomic<uint64_t> g_sampledOutCount{0};
std::atomic<uint64_t> g_acceptedCount{0};
std::atomic<uint64_t> g_exportedCount{0};
std::atomic<uint64_t> g_exportDiscardedCount{0};
constexpr uint64_t PRODUCER_GATE_CLOSED = uint64_t{1} << 63;
constexpr uint64_t PRODUCER_GATE_COUNT_MASK = ~PRODUCER_GATE_CLOSED;
std::atomic<uint64_t> g_producerGate{0};
std::atomic<uint32_t> g_ownerCount{0};
std::atomic<RuntimeMode> g_runtimeMode{RuntimeMode::off};
std::atomic<bool> g_sealed{true};
std::atomic<bool> g_managed{false};
std::atomic<bool> g_ioError{false};
std::array<ExactEvent, kRingCapacity> g_exactEvents{};
std::atomic<uint64_t> g_exactRead{0};
std::atomic<uint64_t> g_exactWrite{0};
std::atomic<uint64_t> g_exactDropped{0};
std::atomic<uint64_t> g_exactInvalidIdentity{0};
std::atomic<uint64_t> g_exactMissingRegistration{0};
std::atomic<uint64_t> g_exactUnsupportedAsync{0};
std::atomic<uint64_t> g_exactUnsupportedMultiHandler{0};
std::atomic<uint64_t> g_exactExported{0};
std::atomic<bool> g_exactEnabled{false};
std::mutex g_exactMutex;
std::atomic<bool> g_stopWorker{false};
std::atomic<bool> g_writerFailureForTest{false};
std::atomic<bool> g_directorySyncFailureForTest{false};
std::atomic_flag g_drainGuard = ATOMIC_FLAG_INIT;

std::mutex g_lifecycleMutex;
std::mutex g_workerMutex;
std::condition_variable g_workerWakeup;
std::thread g_worker;
Binding g_binding;
int g_directoryFd = -1;
pid_t g_processId = 0;
uint64_t g_processStartTicks = 0;
std::array<uint8_t, STREAM_ID_SIZE> g_streamId{};
std::array<uint8_t, SHA256_SIZE> g_metaSha256{};
std::array<uint8_t, SHA256_SIZE> g_exactMetaSha256{};
std::string g_streamHex;
std::string g_prefix;
std::string g_exactPrefix;
uint32_t g_nextSegment = 0;
uint64_t g_nextOrdinal = 0;
uint64_t g_lastSegmentDropped = 0;

uint64_t SteadyClockNs() noexcept
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
std::atomic<ClockForTest> g_clockSource{&SteadyClockNs};
std::atomic<ProducerGateHookForTest> g_producerGateHookForTest{nullptr};
std::atomic<ProducerGateHookForTest> g_producerAdmittedHookForTest{nullptr};
thread_local uint32_t g_exactCallbackDepth = 0;

class ProducerAdmission final {
public:
    ProducerAdmission() noexcept
    {
        if (g_runtimeMode.load(std::memory_order_relaxed) == RuntimeMode::off) {
            return;
        }
        if (const auto hook = g_producerGateHookForTest.load(std::memory_order_relaxed)) {
            hook();
        }
        uint64_t gate = g_producerGate.load(std::memory_order_acquire);
        for (;;) {
            if ((gate & PRODUCER_GATE_CLOSED) != 0 || (gate & PRODUCER_GATE_COUNT_MASK) == PRODUCER_GATE_COUNT_MASK) {
                return;
            }
            if (g_producerGate.compare_exchange_weak(gate, gate + 1, std::memory_order_acq_rel,
                                                     std::memory_order_acquire)) {
                admitted_ = true;
                if (const auto hook = g_producerAdmittedHookForTest.load(std::memory_order_relaxed)) {
                    hook();
                }
                return;
            }
        }
    }

    ~ProducerAdmission()
    {
        if (admitted_) {
            g_producerGate.fetch_sub(1, std::memory_order_release);
        }
    }

    explicit operator bool() const noexcept { return admitted_; }

    ProducerAdmission(const ProducerAdmission&) = delete;
    ProducerAdmission& operator=(const ProducerAdmission&) = delete;

private:
    bool admitted_ = false;
};

thread_local std::unique_ptr<ProducerAdmission> g_exactCallbackAdmission;

void CloseProducerGateAndSeal() noexcept
{
    g_producerGate.fetch_or(PRODUCER_GATE_CLOSED, std::memory_order_acq_rel);
    g_sealed.store(true, std::memory_order_release);
}

void WaitForProducers() noexcept
{
    while ((g_producerGate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK) != 0) {
        std::this_thread::yield();
    }
}

RuntimeMode ParseMode(const char* value) noexcept
{
    if (value != nullptr && std::strcmp(value, "full") == 0) {
        return RuntimeMode::full;
    }
    if (value != nullptr && std::strcmp(value, "sampled") == 0) {
        return RuntimeMode::sampled;
    }
    return RuntimeMode::off;
}

uint64_t SampleHash(const SampleKey& key) noexcept
{
    uint64_t hash = 14695981039346656037ULL;
    const auto add = [&hash](uint8_t byte) { hash = (hash ^ byte) * 1099511628211ULL; };
    for (uint8_t byte : key.writer_guid) {
        add(byte);
    }
    const uint32_t high = static_cast<uint32_t>(key.sequence_high);
    for (unsigned shift = 0; shift != SEQUENCE_WORD_BITS; shift += BITS_PER_BYTE) {
        add(static_cast<uint8_t>(high >> shift));
    }
    for (unsigned shift = 0; shift != SEQUENCE_WORD_BITS; shift += BITS_PER_BYTE) {
        add(static_cast<uint8_t>(key.sequence_low >> shift));
    }
    return hash;
}

void CopyBytes(const uint8_t source[16], uint8_t destination[16]) noexcept
{
    std::copy_n(source, GUID_SIZE, destination);
}

template <typename T>
void PutLe(uint8_t* output, T value) noexcept
{
    using U = std::make_unsigned_t<T>;
    U bits = static_cast<U>(value);
    for (size_t i = 0; i < sizeof(T); ++i) {
        output[i] = static_cast<uint8_t>(bits >> (i * BITS_PER_BYTE));
    }
}

std::array<uint8_t, SHA256_SIZE> Sha256(const uint8_t* data, size_t size) noexcept
{
    std::array<uint8_t, SHA256_SIZE> result{};
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    unsigned int resultSize = 0;
    if (context == nullptr || EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(context, data, size) != 1 || EVP_DigestFinal_ex(context, result.data(), &resultSize) != 1 ||
        resultSize != result.size()) {
        result.fill(0);
        g_ioError.store(true, std::memory_order_relaxed);
    }
    EVP_MD_CTX_free(context);
    return result;
}

bool SafeId(const char* value) noexcept
{
    if (value == nullptr) {
        return false;
    }
    const size_t size = std::strlen(value);
    if (size == 0 || size > MAX_SAFE_ID_LENGTH) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == ':' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool ParseU64(const char* value, uint64_t* output) noexcept
{
    if (value == nullptr || *value == '\0' || *value == '-') {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0') {
        return false;
    }
    *output = static_cast<uint64_t>(parsed);
    return true;
}

bool LowerHex64(const char* value) noexcept
{
    if (value == nullptr || std::strlen(value) != SHA256_HEX_LENGTH) {
        return false;
    }
    for (size_t i = 0; i < SHA256_HEX_LENGTH; ++i) {
        if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'a' && value[i] <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool ParseFd(const char* value, int* output) noexcept
{
    uint64_t parsed = 0;
    if (!ParseU64(value, &parsed) || parsed > static_cast<uint64_t>(INT32_MAX)) {
        return false;
    }
    *output = static_cast<int>(parsed);
    return true;
}

bool ValidateAndDuplicateDirectory(const char* value, int* output) noexcept
{
    int source = -1;
    if (!ParseFd(value, &source)) {
        return false;
    }
    const int statusFlags = fcntl(source, F_GETFL);
    if (statusFlags < 0 || (statusFlags & O_DIRECTORY) == 0) {
        return false;
    }
    struct stat status {};
    if (fstat(source, &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != geteuid() ||
        (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return false;
    }
    const int copy = fcntl(source, F_DUPFD_CLOEXEC, 3);
    if (copy < 0) {
        return false;
    }
    const int sourceFlags = fcntl(source, F_GETFD);
    if (sourceFlags < 0 || fcntl(source, F_SETFD, sourceFlags | FD_CLOEXEC) != 0) {
        close(copy);
        return false;
    }
    *output = copy;
    return true;
}

bool ReadStartTicks(uint64_t* output) noexcept
{
    const int fd = open("/proc/self/stat", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    std::array<char, PROC_STAT_BUFFER_SIZE> buffer{};
    ssize_t count = -1;
    do {
        count = read(fd, buffer.data(), buffer.size() - 1);
    } while (count < 0 && errno == EINTR);
    close(fd);
    if (count <= 0) {
        return false;
    }
    buffer[static_cast<size_t>(count)] = '\0';
    const char* cursor = std::strrchr(buffer.data(), ')');
    if (cursor == nullptr || cursor[1] != ' ') {
        return false;
    }
    cursor += PROC_STAT_COMM_END_LENGTH;
    // cursor starts at field 3; starttime is field 22.
    for (int field = 3; field < 22; ++field) {
        cursor = std::strchr(cursor, ' ');
        if (cursor == nullptr) {
            return false;
        }
        ++cursor;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(cursor, &end, 10);
    if (errno != 0 || end == cursor) {
        return false;
    }
    *output = static_cast<uint64_t>(value);
    return true;
}

bool FillRandom(uint8_t* output, size_t size) noexcept
{
    while (size != 0) {
        const ssize_t count = getrandom(output, size, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        output += count;
        size -= static_cast<size_t>(count);
    }
    return true;
}

std::string Hex(const uint8_t* data, size_t size)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(size * HEX_CHARS_PER_BYTE, '0');
    for (size_t i = 0; i < size; ++i) {
        result[i * HEX_CHARS_PER_BYTE] = digits[data[i] >> NIBBLE_BITS];
        result[i * HEX_CHARS_PER_BYTE + 1] = digits[data[i] & LOW_NIBBLE_MASK];
    }
    return result;
}

const char* ModeName(RuntimeMode value) noexcept
{
    return value == RuntimeMode::full ? "full" : "sampled";
}

uint8_t SamplingAlgorithm(RuntimeMode value) noexcept
{
    return value == RuntimeMode::full ? 0 : 1;
}

uint16_t SamplingPermyriad(RuntimeMode value) noexcept
{
    return value == RuntimeMode::full ? FULL_SAMPLING_PERMYRIAD : SAMPLED_SAMPLING_PERMYRIAD;
}

std::string MetaJson()
{
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_comm_trace.meta.v1\",";
    out << "\"run_id\":\"" << g_binding.runId << "\",";
    out << "\"capability_id\":\"" << g_binding.capabilityId << "\",";
    out << "\"path_id\":\"" << g_binding.pathId << "\",";
    out << "\"deployment_mode\":\"" << g_binding.deploymentMode << "\",";
    out << "\"finalized\":true,";
    out << "\"stream_id\":\"" << g_streamHex << "\",";
    out << "\"producer_pid\":" << g_processId << ',' << "\"producer_start_time_ticks\":" << g_processStartTicks << ',';
    out << "\"topology_generation\":\"" << g_binding.topologyGeneration << "\",";
    out << "\"topology_sha256\":\"" << g_binding.topologySha256 << "\",";
    out << "\"trace_mode\":\"" << ModeName(g_binding.mode) << "\",";
    out << "\"sampling_algorithm\":" << static_cast<unsigned>(SamplingAlgorithm(g_binding.mode)) << ',';
    out << "\"sampling_permyriad\":" << SamplingPermyriad(g_binding.mode) << "}\n";
    return out.str();
}

bool WriteAll(int fd, const uint8_t* data, size_t size) noexcept
{
    while (size != 0) {
        if (g_writerFailureForTest.load(std::memory_order_relaxed)) {
            errno = EIO;
            return false;
        }
        const ssize_t written = write(fd, data, size);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        data += written;
        size -= static_cast<size_t>(written);
    }
    return true;
}

bool PublishFile(const std::string& finalName, const uint8_t* data, size_t size) noexcept
{
    const std::string partName = finalName + ".part";
    const int fd = openat(g_directoryFd, partName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const bool written = WriteAll(fd, data, size);
    const bool synced = written && fdatasync(fd) == 0;
    const bool closed = close(fd) == 0;
    if (!synced || !closed) {
        return false;
    }
    if (renameat(g_directoryFd, partName.c_str(), g_directoryFd, finalName.c_str()) != 0) {
        return false;
    }
    const bool injectSyncFailure = g_directorySyncFailureForTest.exchange(false);
    if (!injectSyncFailure && fsync(g_directoryFd) == 0) {
        return true;
    }

    const bool unlinked = unlinkat(g_directoryFd, finalName.c_str(), 0) == 0;
    const bool rollbackSynced = fsync(g_directoryFd) == 0;
    if (!unlinked || !rollbackSynced) {
        const int poison =
            openat(g_directoryFd, partName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (poison >= 0) {
            static constexpr uint8_t marker[] = "publication rollback unconfirmed\n";
            (void)WriteAll(poison, marker, sizeof(marker) - 1);
            (void)fdatasync(poison);
            (void)close(poison);
            (void)fsync(g_directoryFd);
        }
    }
    return false;
}

void SerializeEvent(const Event& event, uint8_t* output) noexcept
{
    PutLe(output + 0, event.start_timestamp_ns);
    PutLe(output + offsetof(Event, end_timestamp_ns), event.end_timestamp_ns);
    std::copy_n(event.writer_guid, sizeof(event.writer_guid), output + offsetof(Event, writer_guid));
    PutLe(output + offsetof(Event, sequence_high), event.sequence_high);
    PutLe(output + offsetof(Event, sequence_low), event.sequence_low);
    std::copy_n(event.reader_guid, sizeof(event.reader_guid), output + offsetof(Event, reader_guid));
    PutLe(output + offsetof(Event, topic_hash), event.topic_hash);
    output[offsetof(Event, kind)] = event.kind;
    output[offsetof(Event, status)] = event.status;
    output[offsetof(Event, schema_version)] = event.schema_version;
    output[offsetof(Event, reserved)] = event.reserved;
}

size_t DrainInternal(Event* output, size_t capacity) noexcept
{
    if (output == nullptr || capacity == 0 || g_drainGuard.test_and_set(std::memory_order_acquire)) {
        return 0;
    }
    size_t count = 0;
    uint64_t position = g_dequeuePosition.load(std::memory_order_relaxed);
    while (count < capacity) {
        Slot& slot = g_slots[position % kRingCapacity];
        if (slot.sequence.load(std::memory_order_acquire) != position + 1) {
            break;
        }
        output[count++] = slot.event;
        slot.sequence.store(position + kRingCapacity, std::memory_order_release);
        ++position;
    }
    g_dequeuePosition.store(position, std::memory_order_release);
    g_drainGuard.clear(std::memory_order_release);
    return count;
}

void ExportSegment(const Event* events, size_t count) noexcept
{
    if (count == 0) {
        return;
    }
    std::vector<uint8_t> file(STAGE_HEADER_SIZE + count * sizeof(Event), 0);
    for (size_t i = 0; i < count; ++i) {
        SerializeEvent(events[i], file.data() + STAGE_HEADER_SIZE + i * sizeof(Event));
    }
    const auto payloadSha = Sha256(file.data() + STAGE_HEADER_SIZE, count * sizeof(Event));
    uint8_t* header = file.data();
    const uint8_t magic[8] = {'I', 'B', 'M', 'W', 'D', 'C', 'T', 0};
    std::copy_n(magic, sizeof(magic), header);
    PutLe<uint16_t>(header + FILE_VERSION_OFFSET, FILE_FORMAT_VERSION);
    PutLe<uint16_t>(header + FILE_HEADER_SIZE_OFFSET, STAGE_HEADER_SIZE);
    PutLe<uint16_t>(header + STAGE_EVENT_SCHEMA_OFFSET, STAGE_EVENT_SCHEMA);
    PutLe<uint16_t>(header + STAGE_RECORD_SIZE_OFFSET, sizeof(Event));
    header[STAGE_ENDIAN_OFFSET] = FILE_ENDIAN_LITTLE;
    std::copy_n(g_streamId.data(), g_streamId.size(), header + STAGE_STREAM_ID_OFFSET);
    std::copy_n(g_metaSha256.data(), g_metaSha256.size(), header + STAGE_META_SHA_OFFSET);
    PutLe<uint32_t>(header + STAGE_PID_OFFSET, static_cast<uint32_t>(g_processId));
    PutLe<uint32_t>(header + STAGE_SEGMENT_INDEX_OFFSET, g_nextSegment);
    PutLe<uint64_t>(header + STAGE_START_TICKS_OFFSET, g_processStartTicks);
    PutLe<uint64_t>(header + STAGE_FIRST_ORDINAL_OFFSET, g_nextOrdinal);
    PutLe<uint64_t>(header + STAGE_RECORD_COUNT_OFFSET, count);
    const uint64_t dropped = g_droppedCount.load(std::memory_order_relaxed);
    PutLe<uint64_t>(header + STAGE_DROPPED_BEFORE_OFFSET, g_lastSegmentDropped);
    PutLe<uint64_t>(header + STAGE_DROPPED_OFFSET, dropped);
    PutLe<uint64_t>(header + STAGE_INVALID_IDENTITY_OFFSET, g_invalidIdentityCount.load(std::memory_order_relaxed));
    PutLe<uint64_t>(header + STAGE_UNSUPPORTED_ASYNC_OFFSET, g_unsupportedAsyncCount.load(std::memory_order_relaxed));
    std::copy_n(payloadSha.data(), payloadSha.size(), header + STAGE_PAYLOAD_SHA_OFFSET);
    header[STAGE_MODE_OFFSET] = static_cast<uint8_t>(g_binding.mode);
    header[STAGE_SAMPLING_ALGORITHM_OFFSET] = SamplingAlgorithm(g_binding.mode);
    PutLe<uint16_t>(header + STAGE_SAMPLING_PERMYRIAD_OFFSET, SamplingPermyriad(g_binding.mode));

    std::ostringstream name;
    name << g_prefix << '.' << std::setw(SEGMENT_INDEX_WIDTH) << std::setfill('0') << g_nextSegment << ".ibct";
    if (g_ioError.load(std::memory_order_relaxed) || !PublishFile(name.str(), file.data(), file.size())) {
        g_ioError.store(true, std::memory_order_relaxed);
        g_exportDiscardedCount.fetch_add(count, std::memory_order_relaxed);
    } else {
        g_exportedCount.fetch_add(count, std::memory_order_relaxed);
        ++g_nextSegment;
        g_nextOrdinal += count;
        g_lastSegmentDropped = dropped;
    }
}

void DrainAndExport() noexcept
{
    std::array<Event, EXPORT_BATCH_CAPACITY> events{};
    for (;;) {
        const size_t count = DrainInternal(events.data(), events.size());
        if (count == 0) {
            break;
        }
        ExportSegment(events.data(), count);
    }
}

void WorkerMain() noexcept
{
    std::unique_lock<std::mutex> lock(g_workerMutex);
    while (!g_stopWorker.load(std::memory_order_acquire)) {
        g_workerWakeup.wait_for(lock, WORKER_WAKEUP_PERIOD);
        lock.unlock();
        DrainAndExport();
        lock.lock();
    }
    lock.unlock();
    DrainAndExport();
}

uint64_t Pending() noexcept
{
    const uint64_t writePosition = g_enqueuePosition.load(std::memory_order_acquire);
    const uint64_t readPosition = g_dequeuePosition.load(std::memory_order_acquire);
    return writePosition >= readPosition ? writePosition - readPosition : 0;
}

SnapshotV1 Snapshot() noexcept
{
    const bool capturedSealed = g_sealed.load(std::memory_order_acquire);
    const uint32_t active =
        static_cast<uint32_t>(g_producerGate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
    return SnapshotV1{kAbiVersion,
                      sizeof(SnapshotV1),
                      g_droppedCount.load(),
                      g_invalidIdentityCount.load(),
                      g_unsupportedAsyncCount.load(),
                      Pending(),
                      active,
                      static_cast<uint8_t>(capturedSealed),
                      {}};
}

SnapshotV2 Snapshot2() noexcept
{
    const bool capturedSealed = g_sealed.load(std::memory_order_acquire);
    const uint32_t active =
        static_cast<uint32_t>(g_producerGate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
    return SnapshotV2{kAbiVersionV2,
                      sizeof(SnapshotV2),
                      g_droppedCount.load(),
                      g_invalidIdentityCount.load(),
                      g_unsupportedAsyncCount.load(),
                      Pending(),
                      g_eligibleCount.load(),
                      g_sampledOutCount.load(),
                      g_acceptedCount.load(),
                      g_exportedCount.load(),
                      g_exportDiscardedCount.load(),
                      active,
                      g_ownerCount.load(),
                      static_cast<uint8_t>(capturedSealed),
                      static_cast<uint8_t>(g_managed.load()),
                      static_cast<uint8_t>(g_ioError.load()),
                      0};
}

ExactSnapshot ExactSnapshotNow() noexcept
{
    std::lock_guard<std::mutex> lock(g_exactMutex);
    const uint64_t write = g_exactWrite.load(std::memory_order_acquire);
    const uint64_t read = g_exactRead.load(std::memory_order_acquire);
    return ExactSnapshot{kSchemaVersion,
                         sizeof(ExactEvent),
                         write >= read ? write - read : 0,
                         g_exactDropped.load(),
                         g_exactInvalidIdentity.load(),
                         g_exactMissingRegistration.load(),
                         g_exactUnsupportedAsync.load(),
                         g_exactUnsupportedMultiHandler.load()};
}

size_t ExactDrain(ExactEvent* output, size_t capacity) noexcept
{
    if (output == nullptr || capacity == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_exactMutex);
    size_t count = 0;
    uint64_t read = g_exactRead.load(std::memory_order_relaxed);
    const uint64_t write = g_exactWrite.load(std::memory_order_acquire);
    while (count < capacity && read < write) {
        output[count++] = g_exactEvents[read % kRingCapacity];
        ++read;
    }
    g_exactRead.store(read, std::memory_order_release);
    return count;
}

const ExactQuery EXACT_QUERY{kSchemaVersion, sizeof(ExactQuery), &ExactDrain, &ExactSnapshotNow};

void RequestSeal() noexcept
{
    CloseProducerGateAndSeal();
}

void QueryInitialize() noexcept
{
    (void)Initialize();
}

size_t QueryDrain(Event* output, size_t capacity) noexcept
{
    if (g_managed.load(std::memory_order_acquire)) {
        return 0;
    }
    return DrainInternal(output, capacity);
}

void QuerySeal() noexcept
{
    CloseProducerGateAndSeal();
}

const QueryV1 QUERY{kAbiVersion, sizeof(QueryV1), 0, &QueryInitialize, &QueryDrain, &Snapshot, &QuerySeal};

void ResetCountersAndRing() noexcept
{
    g_enqueuePosition.store(0);
    g_dequeuePosition.store(0);
    g_droppedCount.store(0);
    g_invalidIdentityCount.store(0);
    g_unsupportedAsyncCount.store(0);
    g_eligibleCount.store(0);
    g_sampledOutCount.store(0);
    g_acceptedCount.store(0);
    g_exportedCount.store(0);
    g_exportDiscardedCount.store(0);
    g_exactRead.store(0);
    g_exactWrite.store(0);
    g_exactDropped.store(0);
    g_exactInvalidIdentity.store(0);
    g_exactMissingRegistration.store(0);
    g_exactUnsupportedAsync.store(0);
    g_exactUnsupportedMultiHandler.store(0);
    g_exactExported.store(0);
    g_producerGate.store(0, std::memory_order_release);
    for (size_t i = 0; i < kRingCapacity; ++i) {
        g_slots[i].sequence.store(i, std::memory_order_relaxed);
    }
}

bool ParseManagedBinding(RuntimeMode requestedMode, Binding* parsed, int* duplicatedFd) noexcept
{
    const char* run = std::getenv("MW_PERF_RUN_ID");
    const char* capability = std::getenv("MW_PERF_CAPABILITY_ID");
    const char* path = std::getenv("MW_PERF_PATH_ID");
    const char* deployment = std::getenv("MW_PERF_DEPLOYMENT_MODE");
    const char* topologyGeneration = std::getenv("MW_PERF_TOPOLOGY_GENERATION");
    const char* topologySha = std::getenv("MW_PERF_TOPOLOGY_SHA256");
    if (!SafeId(run) || !SafeId(capability) || !SafeId(path) || !SafeId(deployment) ||
        std::strcmp(deployment, "managed") != 0 || !SafeId(topologyGeneration) || !LowerHex64(topologySha) ||
        !ValidateAndDuplicateDirectory(std::getenv("MW_PERF_COMM_TRACE_DIR_FD"), duplicatedFd)) {
        return false;
    }
    *parsed = Binding{run, capability, path, deployment, topologySha, topologyGeneration, requestedMode};
    return true;
}

std::string SealJson(bool finalized)
{
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_comm_trace.seal.v1\",";
    out << "\"run_id\":\"" << g_binding.runId << "\",";
    out << "\"capability_id\":\"" << g_binding.capabilityId << "\",";
    out << "\"path_id\":\"" << g_binding.pathId << "\",";
    out << "\"deployment_mode\":\"" << g_binding.deploymentMode << "\",";
    out << "\"finalized\":" << (finalized ? "true" : "false") << ',' << "\"stream_id\":\"" << g_streamHex << "\",";
    out << "\"producer_pid\":" << g_processId << ',' << "\"producer_start_time_ticks\":" << g_processStartTicks << ',';
    out << "\"trace_mode\":\"" << ModeName(g_binding.mode) << "\",";
    out << "\"sampling_algorithm\":" << static_cast<unsigned>(SamplingAlgorithm(g_binding.mode)) << ',';
    out << "\"sampling_permyriad\":" << SamplingPermyriad(g_binding.mode) << ',';
    out << "\"segment_count\":" << g_nextSegment;
    out << ',' << "\"record_count\":" << g_exportedCount.load() << ',';
    out << "\"exported\":" << g_exportedCount.load() << ',';
    out << "\"dropped\":" << g_droppedCount.load() << ",\"invalid_identity\":" << g_invalidIdentityCount.load() << ',';
    out << "\"unsupported_async\":" << g_unsupportedAsyncCount.load() << ',';
    out << "\"export_discarded\":" << g_exportDiscardedCount.load() << ',';
    out << "\"io_error\":" << (g_ioError.load() ? "true" : "false") << ',';
    out << "\"sealed\":" << (g_sealed.load() ? "true" : "false") << ',' << "\"pending\":" << Pending();
    out << ",\"active_producers\":" << (g_producerGate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
    out << "}\n";
    return out.str();
}

void SerializeExactEvent(const ExactEvent& event, uint8_t* output) noexcept
{
    PutLe(output + 0, event.start_timestamp_ns);
    PutLe(output + offsetof(ExactEvent, end_timestamp_ns), event.end_timestamp_ns);
    std::copy_n(event.writer_guid, sizeof(event.writer_guid), output + offsetof(ExactEvent, writer_guid));
    PutLe(output + offsetof(ExactEvent, sequence_high), event.sequence_high);
    PutLe(output + offsetof(ExactEvent, sequence_low), event.sequence_low);
    std::copy_n(event.reader_guid, sizeof(event.reader_guid), output + offsetof(ExactEvent, reader_guid));
    PutLe(output + offsetof(ExactEvent, callback_registration_id), event.callback_registration_id);
    output[offsetof(ExactEvent, kind)] = event.kind;
    output[offsetof(ExactEvent, status)] = event.status;
    output[offsetof(ExactEvent, schema_version)] = event.schema_version;
    std::copy_n(event.reserved, sizeof(event.reserved), output + offsetof(ExactEvent, reserved));
}

void ExportExact() noexcept
{
    if (!g_exactEnabled.load(std::memory_order_acquire)) {
        return;
    }
    std::array<ExactEvent, kRingCapacity> events{};
    const size_t count = ExactDrain(events.data(), events.size());
    if (count == 0) {
        return;
    }
    constexpr size_t kHeaderSize = 160;
    std::vector<uint8_t> file(kHeaderSize + count * sizeof(ExactEvent), 0);
    for (size_t i = 0; i < count; ++i) {
        SerializeExactEvent(events[i], file.data() + kHeaderSize + i * sizeof(ExactEvent));
    }
    const auto payloadSha = Sha256(file.data() + kHeaderSize, count * sizeof(ExactEvent));
    const uint8_t magic[8] = {'I', 'B', 'M', 'W', 'D', 'C', 'E', 0};
    std::copy_n(magic, sizeof(magic), file.data());
    PutLe<uint16_t>(file.data() + FILE_VERSION_OFFSET, FILE_FORMAT_VERSION);
    PutLe<uint16_t>(file.data() + FILE_HEADER_SIZE_OFFSET, kHeaderSize);
    PutLe<uint16_t>(file.data() + EXACT_RECORD_SIZE_OFFSET, sizeof(ExactEvent));
    file[EXACT_ENDIAN_OFFSET] = FILE_ENDIAN_LITTLE;
    std::copy_n(g_streamId.data(), g_streamId.size(), file.data() + EXACT_STREAM_ID_OFFSET);
    std::copy_n(g_exactMetaSha256.data(), g_exactMetaSha256.size(), file.data() + EXACT_META_SHA_OFFSET);
    PutLe<uint32_t>(file.data() + EXACT_PID_OFFSET, static_cast<uint32_t>(g_processId));
    PutLe<uint64_t>(file.data() + EXACT_START_TICKS_OFFSET, g_processStartTicks);
    PutLe<uint64_t>(file.data() + EXACT_RECORD_COUNT_OFFSET, count);
    PutLe<uint64_t>(file.data() + EXACT_DROPPED_OFFSET, g_exactDropped.load());
    PutLe<uint64_t>(file.data() + EXACT_INVALID_IDENTITY_OFFSET, g_exactInvalidIdentity.load());
    PutLe<uint64_t>(file.data() + EXACT_MISSING_REGISTRATION_OFFSET, g_exactMissingRegistration.load());
    PutLe<uint64_t>(file.data() + EXACT_UNSUPPORTED_ASYNC_OFFSET, g_exactUnsupportedAsync.load());
    PutLe<uint64_t>(file.data() + EXACT_UNSUPPORTED_MULTI_HANDLER_OFFSET, g_exactUnsupportedMultiHandler.load());
    std::copy_n(payloadSha.data(), payloadSha.size(), file.data() + EXACT_PAYLOAD_SHA_OFFSET);
    if (!PublishFile(g_exactPrefix + ".ibce", file.data(), file.size())) {
        g_ioError.store(true, std::memory_order_relaxed);
    } else {
        g_exactExported.store(count, std::memory_order_release);
    }
}

std::string ExactMetaJson()
{
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_exact_callback.meta.v1\",";
    out << "\"run_id\":\"" << g_binding.runId << "\",\"capability_id\":\"" << g_binding.capabilityId;
    out << "\",\"path_id\":\"" << g_binding.pathId << "\",\"deployment_mode\":\"managed\",\"finalized\":true,";
    out << "\"stream_id\":\"" << g_streamHex << "\",\"producer_pid\":" << g_processId;
    out << ",\"producer_start_time_ticks\":" << g_processStartTicks << ",\"topology_generation\":\"";
    out << g_binding.topologyGeneration << "\",\"topology_sha256\":\"" << g_binding.topologySha256;
    out << "\",\"trace_mode\":\"full\",\"record_size\":72}\n";
    return out.str();
}

std::string ExactSealJson(bool finalized)
{
    const ExactSnapshot snapshot = ExactSnapshotNow();
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_exact_callback.seal.v1\",";
    out << "\"run_id\":\"" << g_binding.runId << "\",\"capability_id\":\"" << g_binding.capabilityId;
    out << "\",\"path_id\":\"" << g_binding.pathId;
    out << "\",\"deployment_mode\":\"managed\",\"finalized\":" << (finalized ? "true" : "false") << ",\"stream_id\":\"";
    out << g_streamHex << "\",\"producer_pid\":" << g_processId;
    out << ",\"producer_start_time_ticks\":" << g_processStartTicks;
    out << ",\"trace_mode\":\"full\",\"record_count\":" << g_exactExported.load();
    out << ",\"dropped\":" << snapshot.dropped;
    out << ",\"invalid_identity\":" << snapshot.invalid_identity;
    out << ",\"missing_registration\":" << snapshot.missing_registration;
    out << ",\"unsupported_async\":" << snapshot.unsupported_async;
    out << ",\"unsupported_multi_handler\":" << snapshot.unsupported_multi_handler;
    out << ",\"pending\":" << snapshot.pending << ",\"io_error\":" << (g_ioError.load() ? "true" : "false");
    out << ",\"sealed\":" << (g_sealed.load() ? "true" : "false") << "}\n";
    return out.str();
}

} // namespace

uint32_t TopicHash(const char* data, size_t size) noexcept
{
    uint32_t hash = 2166136261U;
    for (size_t i = 0; i < size; ++i) {
        hash = (hash ^ static_cast<uint8_t>(data[i])) * 16777619U;
    }
    return hash;
}

void CopyGuid(const Guid& source, uint8_t destination[16]) noexcept
{
    std::copy_n(source.guidPrefix.value, sizeof(source.guidPrefix.value), destination);
    std::copy_n(source.entityId.value, sizeof(source.entityId.value), destination + sizeof(source.guidPrefix.value));
}

bool GuidBytesKnown(const uint8_t guid[16]) noexcept
{
    uint8_t combined = 0;
    for (size_t i = 0; i < GUID_SIZE; ++i) {
        combined |= guid[i];
    }
    return combined != 0;
}

bool SampleKeyValid(const SampleKey& key) noexcept
{
    return GuidBytesKnown(key.writer_guid) && !(key.sequence_high == -1 && key.sequence_low == 0);
}

bool MakeSampleKey(const SampleIdentity& identity, SampleKey* output) noexcept
{
    if (output == nullptr) {
        return false;
    }
    CopyGuid(identity.writer_guid(), output->writer_guid);
    output->sequence_high = identity.sequence_number().high;
    output->sequence_low = identity.sequence_number().low;
    return SampleKeyValid(*output);
}

bool MakeDeliveryKey(const SampleIdentity& identity, const Guid& readerGuid, DeliveryKey* output) noexcept
{
    if (output == nullptr || !MakeSampleKey(identity, &output->sample)) {
        return false;
    }
    CopyGuid(readerGuid, output->reader_guid);
    return GuidBytesKnown(output->reader_guid);
}

bool WriterMatches(const SampleKey& key, const Guid& writerGuid) noexcept
{
    uint8_t expected[16];
    CopyGuid(writerGuid, expected);
    return std::memcmp(key.writer_guid, expected, sizeof(expected)) == 0;
}

bool ShouldSample(const SampleKey& key) noexcept
{
    return (SampleHash(key) & 0x0fU) == 0;
}

namespace {

// Another owner already runs the trace: join it when the requested setup matches.
bool JoinRunningTrace(bool requestedManaged, const Binding& parsed, RuntimeMode requestedMode, int parsedFd)
{
    if (g_managed.load() != requestedManaged || (requestedManaged && !(g_binding == parsed)) ||
        g_runtimeMode.load() != requestedMode) {
        if (parsedFd >= 0) {
            close(parsedFd);
        }
        return false;
    }
    if (parsedFd >= 0) {
        close(parsedFd);
    }
    g_ownerCount.fetch_add(1);
    return true;
}

void ResetLifecycleState(RuntimeMode requestedMode, bool requestedManaged)
{
    ResetCountersAndRing();
    g_runtimeMode.store(requestedMode, std::memory_order_release);
    g_managed.store(requestedManaged, std::memory_order_release);
    const char* capability = std::getenv("MW_PERF_CAPABILITY_ID");
    const char* exactRequired = std::getenv("MW_PERF_EXACT_REQUIRED");
    const bool fullManaged = requestedManaged && requestedMode == RuntimeMode::full;
    const bool exactRequested = exactRequired != nullptr && std::strcmp(exactRequired, "1") == 0;
    const bool exactCapable = capability != nullptr && std::strcmp(capability, kExactCapabilityId) == 0;
    g_exactEnabled.store(fullManaged && exactRequested && exactCapable, std::memory_order_release);
    g_sealed.store(false, std::memory_order_release);
    g_ioError.store(false);
    g_stopWorker.store(false);
    g_nextSegment = 0;
    g_nextOrdinal = 0;
    g_lastSegmentDropped = 0;
}

// A managed sink that failed to start leaves the trace off and sealed.
bool AbandonManagedStart(bool clearExact)
{
    close(g_directoryFd);
    g_directoryFd = -1;
    g_runtimeMode.store(RuntimeMode::off);
    g_managed.store(false);
    if (clearExact) {
        g_exactEnabled.store(false);
    }
    g_sealed.store(true);
    return false;
}

bool StartManagedSink(Binding&& parsed, int parsedFd)
{
    g_binding = std::move(parsed);
    g_directoryFd = parsedFd;
    g_processId = getpid();
    if (!ReadStartTicks(&g_processStartTicks) || !FillRandom(g_streamId.data(), g_streamId.size())) {
        return AbandonManagedStart(false);
    }
    g_streamHex = Hex(g_streamId.data(), g_streamId.size());
    g_prefix = "ibmw_dds_trace." + std::to_string(g_processId) + "." + g_streamHex;
    g_exactPrefix = "ibmw_dds_exact." + std::to_string(g_processId) + "." + g_streamHex;
    const std::string meta = MetaJson();
    g_metaSha256 = Sha256(reinterpret_cast<const uint8_t*>(meta.data()), meta.size());
    if (g_ioError.load() ||
        !PublishFile(g_prefix + ".meta.json", reinterpret_cast<const uint8_t*>(meta.data()), meta.size())) {
        return AbandonManagedStart(false);
    }
    if (g_exactEnabled.load(std::memory_order_acquire)) {
        const std::string exactMeta = ExactMetaJson();
        g_exactMetaSha256 = Sha256(reinterpret_cast<const uint8_t*>(exactMeta.data()), exactMeta.size());
        if (g_ioError.load() || !PublishFile(g_exactPrefix + ".exact.meta.json",
                                             reinterpret_cast<const uint8_t*>(exactMeta.data()), exactMeta.size())) {
            return AbandonManagedStart(true);
        }
    }
    try {
        g_worker = std::thread(&WorkerMain);
    } catch (...) {
        return AbandonManagedStart(false);
    }
    return true;
}

} // namespace

bool Initialize() noexcept
{
    // Runtime-off intentionally returns before consulting any other environment,
    // touching lifecycle state/ring slots, reading a clock, opening, or locking.
    const RuntimeMode requestedMode = ParseMode(std::getenv("IBMW_COMM_TRACE"));
    if (requestedMode == RuntimeMode::off) {
        return true;
    }

    const char* sink = std::getenv("IBMW_COMM_TRACE_SINK");
    const bool requestedManaged = sink != nullptr && std::strcmp(sink, "managed") == 0;
    const bool ringOnly = sink == nullptr || std::strcmp(sink, "none") == 0;
    if (!requestedManaged && !ringOnly) {
        return false;
    }

    Binding parsed;
    parsed.mode = requestedMode;
    int parsedFd = -1;
    if (requestedManaged && !ParseManagedBinding(requestedMode, &parsed, &parsedFd)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_lifecycleMutex);
    if (g_ownerCount.load(std::memory_order_relaxed) != 0) {
        return JoinRunningTrace(requestedManaged, parsed, requestedMode, parsedFd);
    }

    ResetLifecycleState(requestedMode, requestedManaged);

    if (requestedManaged && !StartManagedSink(std::move(parsed), parsedFd)) {
        return false;
    }
    g_ownerCount.store(1, std::memory_order_release);
    return true;
}

void Shutdown() noexcept
{
    std::unique_lock<std::mutex> lock(g_lifecycleMutex);
    const uint32_t owners = g_ownerCount.load(std::memory_order_relaxed);
    if (owners == 0) {
        return;
    }
    if (owners > 1) {
        g_ownerCount.store(owners - 1, std::memory_order_release);
        return;
    }
    g_ownerCount.store(0, std::memory_order_release);
    CloseProducerGateAndSeal();
    WaitForProducers();
    const bool wasManaged = g_managed.load(std::memory_order_acquire);
    if (wasManaged) {
        g_stopWorker.store(true, std::memory_order_release);
        g_workerWakeup.notify_all();
        lock.unlock();
        if (g_worker.joinable()) {
            g_worker.join();
        }
        DrainAndExport();
        ExportExact();
        lock.lock();
        const bool finalized = g_sealed.load() && (g_producerGate.load() & PRODUCER_GATE_COUNT_MASK) == 0 &&
                               Pending() == 0 && !g_ioError.load();
        const std::string sealJson = SealJson(finalized);
        if (!PublishFile(g_prefix + ".seal.json", reinterpret_cast<const uint8_t*>(sealJson.data()), sealJson.size())) {
            g_ioError.store(true);
        }
        if (g_exactEnabled.load(std::memory_order_acquire)) {
            const ExactSnapshot exact = ExactSnapshotNow();
            const bool exactFinalized = finalized && exact.pending == 0 && exact.dropped == 0 &&
                                        exact.invalid_identity == 0 && exact.missing_registration == 0 &&
                                        exact.unsupported_async == 0 && exact.unsupported_multi_handler == 0;
            const std::string exactSeal = ExactSealJson(exactFinalized);
            if (!PublishFile(g_exactPrefix + ".exact.seal.json", reinterpret_cast<const uint8_t*>(exactSeal.data()),
                             exactSeal.size())) {
                g_ioError.store(true);
            }
        }
        close(g_directoryFd);
        g_directoryFd = -1;
    }
    g_managed.store(false, std::memory_order_release);
    g_runtimeMode.store(RuntimeMode::off, std::memory_order_release);
}

RuntimeMode Mode() noexcept
{
    return g_runtimeMode.load(std::memory_order_relaxed);
}
bool Active() noexcept
{
    return Mode() != RuntimeMode::off;
}
uint64_t NowNs() noexcept
{
    return g_clockSource.load(std::memory_order_relaxed)();
}

void Submit(Event event) noexcept
{
    const RuntimeMode current = Mode();
    if (current == RuntimeMode::off) {
        return;
    }
    ProducerAdmission admission;
    if (!admission) {
        return;
    }
    g_eligibleCount.fetch_add(1, std::memory_order_relaxed);
    SampleKey key{};
    CopyBytes(event.writer_guid, key.writer_guid);
    key.sequence_high = event.sequence_high;
    key.sequence_low = event.sequence_low;
    if (current == RuntimeMode::sampled && !ShouldSample(key)) {
        g_sampledOutCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_acceptedCount.fetch_add(1, std::memory_order_relaxed);
    if (g_sealed.load(std::memory_order_acquire)) {
        g_droppedCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    uint64_t position = g_enqueuePosition.load(std::memory_order_relaxed);
    for (;;) {
        Slot& slot = g_slots[position % kRingCapacity];
        const uint64_t sequence = slot.sequence.load(std::memory_order_acquire);
        const int64_t difference = static_cast<int64_t>(sequence - position);
        if (difference == 0) {
            if (g_enqueuePosition.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                slot.event = event;
                slot.sequence.store(position + 1, std::memory_order_release);
                g_workerWakeup.notify_one();
                return;
            }
        } else if (difference < 0) {
            g_droppedCount.fetch_add(1, std::memory_order_relaxed);
            return;
        } else {
            position = g_enqueuePosition.load(std::memory_order_relaxed);
        }
    }
}

void InvalidIdentity() noexcept
{
    ProducerAdmission admission;
    if (!admission) {
        return;
    }
    g_invalidIdentityCount.fetch_add(1, std::memory_order_relaxed);
}

void UnsupportedAsync() noexcept
{
    ProducerAdmission admission;
    if (!admission) {
        return;
    }
    g_unsupportedAsyncCount.fetch_add(1, std::memory_order_relaxed);
}

bool ExactActive() noexcept
{
    return Mode() == RuntimeMode::full && g_managed.load(std::memory_order_acquire) &&
           g_exactEnabled.load(std::memory_order_acquire);
}

bool ExactCallbackBegin() noexcept
{
    if (!ExactActive()) {
        return false;
    }
    if (g_exactCallbackDepth != 0) {
        ++g_exactCallbackDepth;
        return true;
    }
    g_exactCallbackAdmission.reset(new (std::nothrow) ProducerAdmission());
    // Allocation failure must remain a fail-closed, noexcept path.
    if (!g_exactCallbackAdmission || !*g_exactCallbackAdmission) {
        g_exactCallbackAdmission.reset();
        return false;
    }
    g_exactCallbackDepth = 1;
    // Keep this admission alive across the complete synchronous handler call.
    // The callback path uses the thread-local marker so its exact records and
    // diagnostics remain part of this same admission.
    return true;
}

void ExactCallbackEnd() noexcept
{
    if (g_exactCallbackDepth == 0) {
        return;
    }
    --g_exactCallbackDepth;
    if (g_exactCallbackDepth != 0) {
        return;
    }
    g_exactCallbackAdmission.reset();
}

void ExactSubmitCallback(uint64_t startNs, uint64_t endNs, const DeliveryKey& key, uint64_t callbackRegistrationId,
                         uint8_t status) noexcept
{
    if (!ExactActive()) {
        return;
    }
    std::optional<ProducerAdmission> admission;
    if (!g_exactCallbackAdmission) {
        admission.emplace();
        if (!*admission) {
            return;
        }
    }
    if (!SampleKeyValid(key.sample) || !GuidBytesKnown(key.reader_guid) || endNs < startNs) {
        g_exactInvalidIdentity.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (callbackRegistrationId == 0) {
        g_exactMissingRegistration.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (g_sealed.load(std::memory_order_acquire)) {
        g_exactDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::lock_guard<std::mutex> lock(g_exactMutex);
    const uint64_t write = g_exactWrite.load(std::memory_order_relaxed);
    const uint64_t read = g_exactRead.load(std::memory_order_acquire);
    if (write - read >= kRingCapacity) {
        g_exactDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ExactEvent event{};
    event.start_timestamp_ns = startNs;
    event.end_timestamp_ns = endNs;
    CopyBytes(key.sample.writer_guid, event.writer_guid);
    event.sequence_high = key.sample.sequence_high;
    event.sequence_low = key.sample.sequence_low;
    CopyBytes(key.reader_guid, event.reader_guid);
    event.callback_registration_id = callbackRegistrationId;
    event.kind = static_cast<uint8_t>(ExactEventKind::callback_span);
    event.status = status;
    event.schema_version = kSchemaVersion;
    g_exactEvents[write % kRingCapacity] = event;
    g_exactWrite.store(write + 1, std::memory_order_release);
}

void ExactInvalidIdentity() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (g_exactCallbackAdmission) {
        g_exactInvalidIdentity.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        g_exactInvalidIdentity.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactMissingRegistration() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (g_exactCallbackAdmission) {
        g_exactMissingRegistration.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        g_exactMissingRegistration.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactUnsupportedAsync() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (g_exactCallbackAdmission) {
        g_exactUnsupportedAsync.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        g_exactUnsupportedAsync.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactUnsupportedMultiHandler() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (g_exactCallbackAdmission) {
        g_exactUnsupportedMultiHandler.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        g_exactUnsupportedMultiHandler.fetch_add(1, std::memory_order_relaxed);
    }
}
const ExactQuery* ExactQueryInternal() noexcept
{
    return &EXACT_QUERY;
}

#ifdef IBMW_COMM_TRACE_TEST_HOOKS
void InjectStageDroppedForTest() noexcept
{
    ProducerAdmission admission;
    if (admission) {
        g_droppedCount.fetch_add(1, std::memory_order_relaxed);
    }
}

void InjectExactDroppedForTest() noexcept
{
    if (!ExactActive()) {
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        g_exactDropped.fetch_add(1, std::memory_order_relaxed);
    }
}

const RuntimeFaultHooksForTest RUNTIME_FAULT_HOOKS_FOR_TEST{
    1,
    sizeof(RuntimeFaultHooksForTest),
    &InjectStageDroppedForTest,
    &InjectExactDroppedForTest,
    &NowNs,
    &TopicHash,
    static_cast<Event (*)(uint64_t, uint64_t, const SampleKey&, uint32_t, EventKind, uint8_t) noexcept>(&MakeEvent),
    &Submit,
    &ExactSubmitCallback};
#endif

#ifdef IBMW_COMM_TRACE_TEST_HOOKS
const QueryV2 QUERY2{kAbiVersionV2, sizeof(QueryV2), reinterpret_cast<uint64_t>(&RUNTIME_FAULT_HOOKS_FOR_TEST),
                     &Snapshot2, &RequestSeal};
#else
const QueryV2 QUERY2{kAbiVersionV2, sizeof(QueryV2), 0, &Snapshot2, &RequestSeal};
#endif

Event MakeEvent(uint64_t startNs, uint64_t endNs, const SampleKey& key, uint32_t topicHash, EventKind kind,
                uint8_t status) noexcept
{
    Event event{};
    event.start_timestamp_ns = startNs;
    event.end_timestamp_ns = endNs;
    CopyBytes(key.writer_guid, event.writer_guid);
    event.sequence_high = key.sequence_high;
    event.sequence_low = key.sequence_low;
    event.topic_hash = topicHash;
    event.kind = static_cast<uint8_t>(kind);
    event.status = status;
    event.schema_version = kSchemaVersion;
    return event;
}

Event MakeEvent(uint64_t startNs, uint64_t endNs, const DeliveryKey& key, uint32_t topicHash, EventKind kind,
                uint8_t status) noexcept
{
    Event event = MakeEvent(startNs, endNs, key.sample, topicHash, kind, status);
    CopyBytes(key.reader_guid, event.reader_guid);
    return event;
}

void ResetForTest() noexcept
{
    while (g_ownerCount.load() != 0) {
        Shutdown();
    }
    std::lock_guard<std::mutex> lock(g_lifecycleMutex);
    ResetCountersAndRing();
    g_runtimeMode.store(RuntimeMode::off);
    g_managed.store(false);
    g_exactEnabled.store(false);
    g_sealed.store(false);
    g_ioError.store(false);
    g_clockSource.store(&SteadyClockNs);
    g_writerFailureForTest.store(false);
    g_directorySyncFailureForTest.store(false);
    g_producerGateHookForTest.store(nullptr);
    g_producerAdmittedHookForTest.store(nullptr);
    g_drainGuard.clear();
}

void SetModeForTest(RuntimeMode value) noexcept
{
    g_runtimeMode.store(value, std::memory_order_release);
}
void SetClockForTest(ClockForTest clock) noexcept
{
    g_clockSource.store(clock == nullptr ? &SteadyClockNs : clock, std::memory_order_release);
}
void SetWriterFailureForTest(bool value) noexcept
{
    g_writerFailureForTest.store(value);
}
void SetDirectorySyncFailureForTest(bool value) noexcept
{
    g_directorySyncFailureForTest.store(value);
}
void SetProducerGateHookForTest(ProducerGateHookForTest hook) noexcept
{
    g_producerGateHookForTest.store(hook, std::memory_order_release);
}
void SetProducerAdmittedHookForTest(ProducerGateHookForTest hook) noexcept
{
    g_producerAdmittedHookForTest.store(hook, std::memory_order_release);
}

void SetExactEnabledForTest(bool value) noexcept
{
    g_exactEnabled.store(value, std::memory_order_release);
    g_managed.store(value, std::memory_order_release);
}

} // namespace ibmw::extensions::dds_extension::comm_trace

extern "C" const ibmw::extensions::dds_extension::comm_trace::QueryV1* ibmw_dds_comm_trace_query_v1() noexcept
{
    return &ibmw::extensions::dds_extension::comm_trace::QUERY;
}

extern "C" const ibmw::extensions::dds_extension::comm_trace::QueryV2* ibmw_dds_comm_trace_query_v2() noexcept
{
    return &ibmw::extensions::dds_extension::comm_trace::QUERY2;
}
