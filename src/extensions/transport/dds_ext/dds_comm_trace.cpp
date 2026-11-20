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

std::array<Slot, kRingCapacity> slots;
std::atomic<uint64_t> enqueue_position{0};
std::atomic<uint64_t> dequeue_position{0};
std::atomic<uint64_t> dropped_count{0};
std::atomic<uint64_t> invalid_identity_count{0};
std::atomic<uint64_t> unsupported_async_count{0};
std::atomic<uint64_t> eligible_count{0};
std::atomic<uint64_t> sampled_out_count{0};
std::atomic<uint64_t> accepted_count{0};
std::atomic<uint64_t> exported_count{0};
std::atomic<uint64_t> export_discarded_count{0};
constexpr uint64_t PRODUCER_GATE_CLOSED = uint64_t{1} << 63;
constexpr uint64_t PRODUCER_GATE_COUNT_MASK = ~PRODUCER_GATE_CLOSED;
std::atomic<uint64_t> producer_gate{0};
std::atomic<uint32_t> owner_count{0};
std::atomic<RuntimeMode> runtime_mode{RuntimeMode::off};
std::atomic<bool> sealed{true};
std::atomic<bool> managed{false};
std::atomic<bool> io_error{false};
std::array<ExactEvent, kRingCapacity> exact_events{};
std::atomic<uint64_t> exact_read{0};
std::atomic<uint64_t> exact_write{0};
std::atomic<uint64_t> exact_dropped{0};
std::atomic<uint64_t> exact_invalid_identity{0};
std::atomic<uint64_t> exact_missing_registration{0};
std::atomic<uint64_t> exact_unsupported_async{0};
std::atomic<uint64_t> exact_unsupported_multi_handler{0};
std::atomic<uint64_t> exact_exported{0};
std::atomic<bool> exact_enabled{false};
std::mutex exact_mutex;
std::atomic<bool> stop_worker{false};
std::atomic<bool> writer_failure_for_test{false};
std::atomic<bool> directory_sync_failure_for_test{false};
std::atomic_flag drain_guard = ATOMIC_FLAG_INIT;

std::mutex lifecycle_mutex;
std::mutex worker_mutex;
std::condition_variable worker_wakeup;
std::thread worker;
Binding binding;
int directory_fd = -1;
pid_t process_id = 0;
uint64_t process_start_ticks = 0;
std::array<uint8_t, STREAM_ID_SIZE> stream_id{};
std::array<uint8_t, SHA256_SIZE> meta_sha256{};
std::array<uint8_t, SHA256_SIZE> exact_meta_sha256{};
std::string stream_hex;
std::string prefix;
std::string exact_prefix;
uint32_t next_segment = 0;
uint64_t next_ordinal = 0;
uint64_t last_segment_dropped = 0;

uint64_t SteadyClockNs() noexcept
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
std::atomic<ClockForTest> clock_source{&SteadyClockNs};
std::atomic<ProducerGateHookForTest> producer_gate_hook_for_test{nullptr};
std::atomic<ProducerGateHookForTest> producer_admitted_hook_for_test{nullptr};
thread_local uint32_t exact_callback_depth = 0;

class ProducerAdmission final {
public:
    ProducerAdmission() noexcept
    {
        if (runtime_mode.load(std::memory_order_relaxed) == RuntimeMode::off) {
            return;
        }
        if (const auto hook = producer_gate_hook_for_test.load(std::memory_order_relaxed)) {
            hook();
        }
        uint64_t gate = producer_gate.load(std::memory_order_acquire);
        for (;;) {
            if ((gate & PRODUCER_GATE_CLOSED) != 0 || (gate & PRODUCER_GATE_COUNT_MASK) == PRODUCER_GATE_COUNT_MASK) {
                return;
            }
            if (producer_gate.compare_exchange_weak(gate, gate + 1, std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
                admitted_ = true;
                if (const auto hook = producer_admitted_hook_for_test.load(std::memory_order_relaxed)) {
                    hook();
                }
                return;
            }
        }
    }

    ~ProducerAdmission()
    {
        if (admitted_) {
            producer_gate.fetch_sub(1, std::memory_order_release);
        }
    }

    explicit operator bool() const noexcept { return admitted_; }

    ProducerAdmission(const ProducerAdmission&) = delete;
    ProducerAdmission& operator=(const ProducerAdmission&) = delete;

private:
    bool admitted_ = false;
};

thread_local std::unique_ptr<ProducerAdmission> exact_callback_admission;

void CloseProducerGateAndSeal() noexcept
{
    producer_gate.fetch_or(PRODUCER_GATE_CLOSED, std::memory_order_acq_rel);
    sealed.store(true, std::memory_order_release);
}

void WaitForProducers() noexcept
{
    while ((producer_gate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK) != 0) {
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
        io_error.store(true, std::memory_order_relaxed);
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
    out << "\"run_id\":\"" << binding.runId << "\",";
    out << "\"capability_id\":\"" << binding.capabilityId << "\",";
    out << "\"path_id\":\"" << binding.pathId << "\",";
    out << "\"deployment_mode\":\"" << binding.deploymentMode << "\",";
    out << "\"finalized\":true,";
    out << "\"stream_id\":\"" << stream_hex << "\",";
    out << "\"producer_pid\":" << process_id << ',' << "\"producer_start_time_ticks\":" << process_start_ticks << ',';
    out << "\"topology_generation\":\"" << binding.topologyGeneration << "\",";
    out << "\"topology_sha256\":\"" << binding.topologySha256 << "\",";
    out << "\"trace_mode\":\"" << ModeName(binding.mode) << "\",";
    out << "\"sampling_algorithm\":" << static_cast<unsigned>(SamplingAlgorithm(binding.mode)) << ',';
    out << "\"sampling_permyriad\":" << SamplingPermyriad(binding.mode) << "}\n";
    return out.str();
}

bool WriteAll(int fd, const uint8_t* data, size_t size) noexcept
{
    while (size != 0) {
        if (writer_failure_for_test.load(std::memory_order_relaxed)) {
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
    const int fd = openat(directory_fd, partName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const bool written = WriteAll(fd, data, size);
    const bool synced = written && fdatasync(fd) == 0;
    const bool closed = close(fd) == 0;
    if (!synced || !closed) {
        return false;
    }
    if (renameat(directory_fd, partName.c_str(), directory_fd, finalName.c_str()) != 0) {
        return false;
    }
    const bool injectSyncFailure = directory_sync_failure_for_test.exchange(false);
    if (!injectSyncFailure && fsync(directory_fd) == 0) {
        return true;
    }

    const bool unlinked = unlinkat(directory_fd, finalName.c_str(), 0) == 0;
    const bool rollbackSynced = fsync(directory_fd) == 0;
    if (!unlinked || !rollbackSynced) {
        const int poison =
            openat(directory_fd, partName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (poison >= 0) {
            static constexpr uint8_t marker[] = "publication rollback unconfirmed\n";
            (void)WriteAll(poison, marker, sizeof(marker) - 1);
            (void)fdatasync(poison);
            (void)close(poison);
            (void)fsync(directory_fd);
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
    if (output == nullptr || capacity == 0 || drain_guard.test_and_set(std::memory_order_acquire)) {
        return 0;
    }
    size_t count = 0;
    uint64_t position = dequeue_position.load(std::memory_order_relaxed);
    while (count < capacity) {
        Slot& slot = slots[position % kRingCapacity];
        if (slot.sequence.load(std::memory_order_acquire) != position + 1) {
            break;
        }
        output[count++] = slot.event;
        slot.sequence.store(position + kRingCapacity, std::memory_order_release);
        ++position;
    }
    dequeue_position.store(position, std::memory_order_release);
    drain_guard.clear(std::memory_order_release);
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
    std::copy_n(stream_id.data(), stream_id.size(), header + STAGE_STREAM_ID_OFFSET);
    std::copy_n(meta_sha256.data(), meta_sha256.size(), header + STAGE_META_SHA_OFFSET);
    PutLe<uint32_t>(header + STAGE_PID_OFFSET, static_cast<uint32_t>(process_id));
    PutLe<uint32_t>(header + STAGE_SEGMENT_INDEX_OFFSET, next_segment);
    PutLe<uint64_t>(header + STAGE_START_TICKS_OFFSET, process_start_ticks);
    PutLe<uint64_t>(header + STAGE_FIRST_ORDINAL_OFFSET, next_ordinal);
    PutLe<uint64_t>(header + STAGE_RECORD_COUNT_OFFSET, count);
    const uint64_t dropped = dropped_count.load(std::memory_order_relaxed);
    PutLe<uint64_t>(header + STAGE_DROPPED_BEFORE_OFFSET, last_segment_dropped);
    PutLe<uint64_t>(header + STAGE_DROPPED_OFFSET, dropped);
    PutLe<uint64_t>(header + STAGE_INVALID_IDENTITY_OFFSET, invalid_identity_count.load(std::memory_order_relaxed));
    PutLe<uint64_t>(header + STAGE_UNSUPPORTED_ASYNC_OFFSET, unsupported_async_count.load(std::memory_order_relaxed));
    std::copy_n(payloadSha.data(), payloadSha.size(), header + STAGE_PAYLOAD_SHA_OFFSET);
    header[STAGE_MODE_OFFSET] = static_cast<uint8_t>(binding.mode);
    header[STAGE_SAMPLING_ALGORITHM_OFFSET] = SamplingAlgorithm(binding.mode);
    PutLe<uint16_t>(header + STAGE_SAMPLING_PERMYRIAD_OFFSET, SamplingPermyriad(binding.mode));

    std::ostringstream name;
    name << prefix << '.' << std::setw(SEGMENT_INDEX_WIDTH) << std::setfill('0') << next_segment << ".ibct";
    if (io_error.load(std::memory_order_relaxed) || !PublishFile(name.str(), file.data(), file.size())) {
        io_error.store(true, std::memory_order_relaxed);
        export_discarded_count.fetch_add(count, std::memory_order_relaxed);
    } else {
        exported_count.fetch_add(count, std::memory_order_relaxed);
        ++next_segment;
        next_ordinal += count;
        last_segment_dropped = dropped;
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
    std::unique_lock<std::mutex> lock(worker_mutex);
    while (!stop_worker.load(std::memory_order_acquire)) {
        worker_wakeup.wait_for(lock, WORKER_WAKEUP_PERIOD);
        lock.unlock();
        DrainAndExport();
        lock.lock();
    }
    lock.unlock();
    DrainAndExport();
}

uint64_t Pending() noexcept
{
    const uint64_t writePosition = enqueue_position.load(std::memory_order_acquire);
    const uint64_t readPosition = dequeue_position.load(std::memory_order_acquire);
    return writePosition >= readPosition ? writePosition - readPosition : 0;
}

SnapshotV1 Snapshot() noexcept
{
    const bool capturedSealed = sealed.load(std::memory_order_acquire);
    const uint32_t active =
        static_cast<uint32_t>(producer_gate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
    return SnapshotV1{kAbiVersion,
                      sizeof(SnapshotV1),
                      dropped_count.load(),
                      invalid_identity_count.load(),
                      unsupported_async_count.load(),
                      Pending(),
                      active,
                      static_cast<uint8_t>(capturedSealed),
                      {}};
}

SnapshotV2 Snapshot2() noexcept
{
    const bool capturedSealed = sealed.load(std::memory_order_acquire);
    const uint32_t active =
        static_cast<uint32_t>(producer_gate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
    return SnapshotV2{kAbiVersionV2,
                      sizeof(SnapshotV2),
                      dropped_count.load(),
                      invalid_identity_count.load(),
                      unsupported_async_count.load(),
                      Pending(),
                      eligible_count.load(),
                      sampled_out_count.load(),
                      accepted_count.load(),
                      exported_count.load(),
                      export_discarded_count.load(),
                      active,
                      owner_count.load(),
                      static_cast<uint8_t>(capturedSealed),
                      static_cast<uint8_t>(managed.load()),
                      static_cast<uint8_t>(io_error.load()),
                      0};
}

ExactSnapshot ExactSnapshotNow() noexcept
{
    std::lock_guard<std::mutex> lock(exact_mutex);
    const uint64_t write = exact_write.load(std::memory_order_acquire);
    const uint64_t read = exact_read.load(std::memory_order_acquire);
    return ExactSnapshot{kSchemaVersion,
                         sizeof(ExactEvent),
                         write >= read ? write - read : 0,
                         exact_dropped.load(),
                         exact_invalid_identity.load(),
                         exact_missing_registration.load(),
                         exact_unsupported_async.load(),
                         exact_unsupported_multi_handler.load()};
}

size_t ExactDrain(ExactEvent* output, size_t capacity) noexcept
{
    if (output == nullptr || capacity == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(exact_mutex);
    size_t count = 0;
    uint64_t read = exact_read.load(std::memory_order_relaxed);
    const uint64_t write = exact_write.load(std::memory_order_acquire);
    while (count < capacity && read < write) {
        output[count++] = exact_events[read % kRingCapacity];
        ++read;
    }
    exact_read.store(read, std::memory_order_release);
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
    if (managed.load(std::memory_order_acquire)) {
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
    enqueue_position.store(0);
    dequeue_position.store(0);
    dropped_count.store(0);
    invalid_identity_count.store(0);
    unsupported_async_count.store(0);
    eligible_count.store(0);
    sampled_out_count.store(0);
    accepted_count.store(0);
    exported_count.store(0);
    export_discarded_count.store(0);
    exact_read.store(0);
    exact_write.store(0);
    exact_dropped.store(0);
    exact_invalid_identity.store(0);
    exact_missing_registration.store(0);
    exact_unsupported_async.store(0);
    exact_unsupported_multi_handler.store(0);
    exact_exported.store(0);
    producer_gate.store(0, std::memory_order_release);
    for (size_t i = 0; i < kRingCapacity; ++i) {
        slots[i].sequence.store(i, std::memory_order_relaxed);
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
    out << "\"run_id\":\"" << binding.runId << "\",";
    out << "\"capability_id\":\"" << binding.capabilityId << "\",";
    out << "\"path_id\":\"" << binding.pathId << "\",";
    out << "\"deployment_mode\":\"" << binding.deploymentMode << "\",";
    out << "\"finalized\":" << (finalized ? "true" : "false") << ',' << "\"stream_id\":\"" << stream_hex << "\",";
    out << "\"producer_pid\":" << process_id << ',' << "\"producer_start_time_ticks\":" << process_start_ticks << ',';
    out << "\"trace_mode\":\"" << ModeName(binding.mode) << "\",";
    out << "\"sampling_algorithm\":" << static_cast<unsigned>(SamplingAlgorithm(binding.mode)) << ',';
    out << "\"sampling_permyriad\":" << SamplingPermyriad(binding.mode) << ',' << "\"segment_count\":" << next_segment;
    out << ',' << "\"record_count\":" << exported_count.load() << ',';
    out << "\"exported\":" << exported_count.load() << ',';
    out << "\"dropped\":" << dropped_count.load() << ",\"invalid_identity\":" << invalid_identity_count.load() << ',';
    out << "\"unsupported_async\":" << unsupported_async_count.load() << ',';
    out << "\"export_discarded\":" << export_discarded_count.load() << ',';
    out << "\"io_error\":" << (io_error.load() ? "true" : "false") << ',';
    out << "\"sealed\":" << (sealed.load() ? "true" : "false") << ',' << "\"pending\":" << Pending();
    out << ",\"active_producers\":" << (producer_gate.load(std::memory_order_acquire) & PRODUCER_GATE_COUNT_MASK);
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
    if (!exact_enabled.load(std::memory_order_acquire)) {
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
    std::copy_n(stream_id.data(), stream_id.size(), file.data() + EXACT_STREAM_ID_OFFSET);
    std::copy_n(exact_meta_sha256.data(), exact_meta_sha256.size(), file.data() + EXACT_META_SHA_OFFSET);
    PutLe<uint32_t>(file.data() + EXACT_PID_OFFSET, static_cast<uint32_t>(process_id));
    PutLe<uint64_t>(file.data() + EXACT_START_TICKS_OFFSET, process_start_ticks);
    PutLe<uint64_t>(file.data() + EXACT_RECORD_COUNT_OFFSET, count);
    PutLe<uint64_t>(file.data() + EXACT_DROPPED_OFFSET, exact_dropped.load());
    PutLe<uint64_t>(file.data() + EXACT_INVALID_IDENTITY_OFFSET, exact_invalid_identity.load());
    PutLe<uint64_t>(file.data() + EXACT_MISSING_REGISTRATION_OFFSET, exact_missing_registration.load());
    PutLe<uint64_t>(file.data() + EXACT_UNSUPPORTED_ASYNC_OFFSET, exact_unsupported_async.load());
    PutLe<uint64_t>(file.data() + EXACT_UNSUPPORTED_MULTI_HANDLER_OFFSET, exact_unsupported_multi_handler.load());
    std::copy_n(payloadSha.data(), payloadSha.size(), file.data() + EXACT_PAYLOAD_SHA_OFFSET);
    if (!PublishFile(exact_prefix + ".ibce", file.data(), file.size())) {
        io_error.store(true, std::memory_order_relaxed);
    } else {
        exact_exported.store(count, std::memory_order_release);
    }
}

std::string ExactMetaJson()
{
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_exact_callback.meta.v1\",";
    out << "\"run_id\":\"" << binding.runId << "\",\"capability_id\":\"" << binding.capabilityId;
    out << "\",\"path_id\":\"" << binding.pathId << "\",\"deployment_mode\":\"managed\",\"finalized\":true,";
    out << "\"stream_id\":\"" << stream_hex << "\",\"producer_pid\":" << process_id;
    out << ",\"producer_start_time_ticks\":" << process_start_ticks << ",\"topology_generation\":\"";
    out << binding.topologyGeneration << "\",\"topology_sha256\":\"" << binding.topologySha256;
    out << "\",\"trace_mode\":\"full\",\"record_size\":72}\n";
    return out.str();
}

std::string ExactSealJson(bool finalized)
{
    const ExactSnapshot snapshot = ExactSnapshotNow();
    std::ostringstream out;
    out << "{\"schema\":\"mw_perf.dds_exact_callback.seal.v1\",";
    out << "\"run_id\":\"" << binding.runId << "\",\"capability_id\":\"" << binding.capabilityId;
    out << "\",\"path_id\":\"" << binding.pathId;
    out << "\",\"deployment_mode\":\"managed\",\"finalized\":" << (finalized ? "true" : "false") << ",\"stream_id\":\"";
    out << stream_hex << "\",\"producer_pid\":" << process_id;
    out << ",\"producer_start_time_ticks\":" << process_start_ticks;
    out << ",\"trace_mode\":\"full\",\"record_count\":" << exact_exported.load() << ",\"dropped\":" << snapshot.dropped;
    out << ",\"invalid_identity\":" << snapshot.invalid_identity;
    out << ",\"missing_registration\":" << snapshot.missing_registration;
    out << ",\"unsupported_async\":" << snapshot.unsupported_async;
    out << ",\"unsupported_multi_handler\":" << snapshot.unsupported_multi_handler;
    out << ",\"pending\":" << snapshot.pending << ",\"io_error\":" << (io_error.load() ? "true" : "false");
    out << ",\"sealed\":" << (sealed.load() ? "true" : "false") << "}\n";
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
    if (managed.load() != requestedManaged || (requestedManaged && !(binding == parsed)) ||
        runtime_mode.load() != requestedMode) {
        if (parsedFd >= 0) {
            close(parsedFd);
        }
        return false;
    }
    if (parsedFd >= 0) {
        close(parsedFd);
    }
    owner_count.fetch_add(1);
    return true;
}

void ResetLifecycleState(RuntimeMode requestedMode, bool requestedManaged)
{
    ResetCountersAndRing();
    runtime_mode.store(requestedMode, std::memory_order_release);
    managed.store(requestedManaged, std::memory_order_release);
    const char* capability = std::getenv("MW_PERF_CAPABILITY_ID");
    const char* exactRequired = std::getenv("MW_PERF_EXACT_REQUIRED");
    exact_enabled.store(requestedManaged && requestedMode == RuntimeMode::full && exactRequired != nullptr &&
                            std::strcmp(exactRequired, "1") == 0 && capability != nullptr &&
                            std::strcmp(capability, kExactCapabilityId) == 0,
                        std::memory_order_release);
    sealed.store(false, std::memory_order_release);
    io_error.store(false);
    stop_worker.store(false);
    next_segment = 0;
    next_ordinal = 0;
    last_segment_dropped = 0;
}

// A managed sink that failed to start leaves the trace off and sealed.
bool AbandonManagedStart(bool clearExact)
{
    close(directory_fd);
    directory_fd = -1;
    runtime_mode.store(RuntimeMode::off);
    managed.store(false);
    if (clearExact) {
        exact_enabled.store(false);
    }
    sealed.store(true);
    return false;
}

bool StartManagedSink(Binding&& parsed, int parsedFd)
{
    binding = std::move(parsed);
    directory_fd = parsedFd;
    process_id = getpid();
    if (!ReadStartTicks(&process_start_ticks) || !FillRandom(stream_id.data(), stream_id.size())) {
        return AbandonManagedStart(false);
    }
    stream_hex = Hex(stream_id.data(), stream_id.size());
    prefix = "ibmw_dds_trace." + std::to_string(process_id) + "." + stream_hex;
    exact_prefix = "ibmw_dds_exact." + std::to_string(process_id) + "." + stream_hex;
    const std::string meta = MetaJson();
    meta_sha256 = Sha256(reinterpret_cast<const uint8_t*>(meta.data()), meta.size());
    if (io_error.load() ||
        !PublishFile(prefix + ".meta.json", reinterpret_cast<const uint8_t*>(meta.data()), meta.size())) {
        return AbandonManagedStart(false);
    }
    if (exact_enabled.load(std::memory_order_acquire)) {
        const std::string exactMeta = ExactMetaJson();
        exact_meta_sha256 = Sha256(reinterpret_cast<const uint8_t*>(exactMeta.data()), exactMeta.size());
        if (io_error.load() || !PublishFile(exact_prefix + ".exact.meta.json",
                                            reinterpret_cast<const uint8_t*>(exactMeta.data()), exactMeta.size())) {
            return AbandonManagedStart(true);
        }
    }
    try {
        worker = std::thread(&WorkerMain);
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

    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    if (owner_count.load(std::memory_order_relaxed) != 0) {
        return JoinRunningTrace(requestedManaged, parsed, requestedMode, parsedFd);
    }

    ResetLifecycleState(requestedMode, requestedManaged);

    if (requestedManaged && !StartManagedSink(std::move(parsed), parsedFd)) {
        return false;
    }
    owner_count.store(1, std::memory_order_release);
    return true;
}

void Shutdown() noexcept
{
    std::unique_lock<std::mutex> lock(lifecycle_mutex);
    const uint32_t owners = owner_count.load(std::memory_order_relaxed);
    if (owners == 0) {
        return;
    }
    if (owners > 1) {
        owner_count.store(owners - 1, std::memory_order_release);
        return;
    }
    owner_count.store(0, std::memory_order_release);
    CloseProducerGateAndSeal();
    WaitForProducers();
    const bool wasManaged = managed.load(std::memory_order_acquire);
    if (wasManaged) {
        stop_worker.store(true, std::memory_order_release);
        worker_wakeup.notify_all();
        lock.unlock();
        if (worker.joinable()) {
            worker.join();
        }
        DrainAndExport();
        ExportExact();
        lock.lock();
        const bool finalized = sealed.load() && (producer_gate.load() & PRODUCER_GATE_COUNT_MASK) == 0 &&
                               Pending() == 0 && !io_error.load();
        const std::string sealJson = SealJson(finalized);
        if (!PublishFile(prefix + ".seal.json", reinterpret_cast<const uint8_t*>(sealJson.data()), sealJson.size())) {
            io_error.store(true);
        }
        if (exact_enabled.load(std::memory_order_acquire)) {
            const ExactSnapshot exact = ExactSnapshotNow();
            const bool exactFinalized = finalized && exact.pending == 0 && exact.dropped == 0 &&
                                        exact.invalid_identity == 0 && exact.missing_registration == 0 &&
                                        exact.unsupported_async == 0 && exact.unsupported_multi_handler == 0;
            const std::string exactSeal = ExactSealJson(exactFinalized);
            if (!PublishFile(exact_prefix + ".exact.seal.json", reinterpret_cast<const uint8_t*>(exactSeal.data()),
                             exactSeal.size())) {
                io_error.store(true);
            }
        }
        close(directory_fd);
        directory_fd = -1;
    }
    managed.store(false, std::memory_order_release);
    runtime_mode.store(RuntimeMode::off, std::memory_order_release);
}

RuntimeMode Mode() noexcept
{
    return runtime_mode.load(std::memory_order_relaxed);
}
bool Active() noexcept
{
    return Mode() != RuntimeMode::off;
}
uint64_t NowNs() noexcept
{
    return clock_source.load(std::memory_order_relaxed)();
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
    eligible_count.fetch_add(1, std::memory_order_relaxed);
    SampleKey key{};
    CopyBytes(event.writer_guid, key.writer_guid);
    key.sequence_high = event.sequence_high;
    key.sequence_low = event.sequence_low;
    if (current == RuntimeMode::sampled && !ShouldSample(key)) {
        sampled_out_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    accepted_count.fetch_add(1, std::memory_order_relaxed);
    if (sealed.load(std::memory_order_acquire)) {
        dropped_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    uint64_t position = enqueue_position.load(std::memory_order_relaxed);
    for (;;) {
        Slot& slot = slots[position % kRingCapacity];
        const uint64_t sequence = slot.sequence.load(std::memory_order_acquire);
        const int64_t difference = static_cast<int64_t>(sequence - position);
        if (difference == 0) {
            if (enqueue_position.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                slot.event = event;
                slot.sequence.store(position + 1, std::memory_order_release);
                worker_wakeup.notify_one();
                return;
            }
        } else if (difference < 0) {
            dropped_count.fetch_add(1, std::memory_order_relaxed);
            return;
        } else {
            position = enqueue_position.load(std::memory_order_relaxed);
        }
    }
}

void InvalidIdentity() noexcept
{
    ProducerAdmission admission;
    if (!admission) {
        return;
    }
    invalid_identity_count.fetch_add(1, std::memory_order_relaxed);
}

void UnsupportedAsync() noexcept
{
    ProducerAdmission admission;
    if (!admission) {
        return;
    }
    unsupported_async_count.fetch_add(1, std::memory_order_relaxed);
}

bool ExactActive() noexcept
{
    return Mode() == RuntimeMode::full && managed.load(std::memory_order_acquire) &&
           exact_enabled.load(std::memory_order_acquire);
}

bool ExactCallbackBegin() noexcept
{
    if (!ExactActive()) {
        return false;
    }
    if (exact_callback_depth != 0) {
        ++exact_callback_depth;
        return true;
    }
    exact_callback_admission.reset(new (std::nothrow) ProducerAdmission());
    // Allocation failure must remain a fail-closed, noexcept path.
    if (!exact_callback_admission || !*exact_callback_admission) {
        exact_callback_admission.reset();
        return false;
    }
    exact_callback_depth = 1;
    // Keep this admission alive across the complete synchronous handler call.
    // The callback path uses the thread-local marker so its exact records and
    // diagnostics remain part of this same admission.
    return true;
}

void ExactCallbackEnd() noexcept
{
    if (exact_callback_depth == 0) {
        return;
    }
    --exact_callback_depth;
    if (exact_callback_depth != 0) {
        return;
    }
    exact_callback_admission.reset();
}

void ExactSubmitCallback(uint64_t startNs, uint64_t endNs, const DeliveryKey& key, uint64_t callbackRegistrationId,
                         uint8_t status) noexcept
{
    if (!ExactActive()) {
        return;
    }
    std::optional<ProducerAdmission> admission;
    if (!exact_callback_admission) {
        admission.emplace();
        if (!*admission) {
            return;
        }
    }
    if (!SampleKeyValid(key.sample) || !GuidBytesKnown(key.reader_guid) || endNs < startNs) {
        exact_invalid_identity.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (callbackRegistrationId == 0) {
        exact_missing_registration.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (sealed.load(std::memory_order_acquire)) {
        exact_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::lock_guard<std::mutex> lock(exact_mutex);
    const uint64_t write = exact_write.load(std::memory_order_relaxed);
    const uint64_t read = exact_read.load(std::memory_order_acquire);
    if (write - read >= kRingCapacity) {
        exact_dropped.fetch_add(1, std::memory_order_relaxed);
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
    exact_events[write % kRingCapacity] = event;
    exact_write.store(write + 1, std::memory_order_release);
}

void ExactInvalidIdentity() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (exact_callback_admission) {
        exact_invalid_identity.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        exact_invalid_identity.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactMissingRegistration() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (exact_callback_admission) {
        exact_missing_registration.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        exact_missing_registration.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactUnsupportedAsync() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (exact_callback_admission) {
        exact_unsupported_async.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        exact_unsupported_async.fetch_add(1, std::memory_order_relaxed);
    }
}
void ExactUnsupportedMultiHandler() noexcept
{
    if (!ExactActive()) {
        return;
    }
    if (exact_callback_admission) {
        exact_unsupported_multi_handler.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        exact_unsupported_multi_handler.fetch_add(1, std::memory_order_relaxed);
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
        dropped_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void InjectExactDroppedForTest() noexcept
{
    if (!ExactActive()) {
        return;
    }
    ProducerAdmission admission;
    if (admission) {
        exact_dropped.fetch_add(1, std::memory_order_relaxed);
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
    while (owner_count.load() != 0) {
        Shutdown();
    }
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    ResetCountersAndRing();
    runtime_mode.store(RuntimeMode::off);
    managed.store(false);
    exact_enabled.store(false);
    sealed.store(false);
    io_error.store(false);
    clock_source.store(&SteadyClockNs);
    writer_failure_for_test.store(false);
    directory_sync_failure_for_test.store(false);
    producer_gate_hook_for_test.store(nullptr);
    producer_admitted_hook_for_test.store(nullptr);
    drain_guard.clear();
}

void SetModeForTest(RuntimeMode value) noexcept
{
    runtime_mode.store(value, std::memory_order_release);
}
void SetClockForTest(ClockForTest clock) noexcept
{
    clock_source.store(clock == nullptr ? &SteadyClockNs : clock, std::memory_order_release);
}
void SetWriterFailureForTest(bool value) noexcept
{
    writer_failure_for_test.store(value);
}
void SetDirectorySyncFailureForTest(bool value) noexcept
{
    directory_sync_failure_for_test.store(value);
}
void SetProducerGateHookForTest(ProducerGateHookForTest hook) noexcept
{
    producer_gate_hook_for_test.store(hook, std::memory_order_release);
}
void SetProducerAdmittedHookForTest(ProducerGateHookForTest hook) noexcept
{
    producer_admitted_hook_for_test.store(hook, std::memory_order_release);
}

void SetExactEnabledForTest(bool value) noexcept
{
    exact_enabled.store(value, std::memory_order_release);
    managed.store(value, std::memory_order_release);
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
