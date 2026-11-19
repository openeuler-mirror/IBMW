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

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/socket.h>
#if !__has_include(<sys/sysmacros.h>)
#error "runtime map identity requires sys/sysmacros.h"
#endif
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <poll.h>
#if !__has_include(<sys/prctl.h>)
#error "descendant_policy=forbid requires sys/prctl.h"
#endif
#include <sys/prctl.h>
#if !defined(PR_SET_CHILD_SUBREAPER) || !defined(PR_SET_PDEATHSIG)
#error "descendant_policy=forbid requires subreaper and parent-death prctl constants"
#endif
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
constexpr size_t kMaxResult = 32768;
constexpr uint64_t kMaxMember = 32ULL * 1024 * 1024;
constexpr uint64_t kMaxArchive = 64ULL * 1024 * 1024;
constexpr size_t kMaxEntries = 4096;
constexpr std::string_view kV2Role = "exact_anchor";
constexpr std::string_view kV2Capability = "dds.ordinary.nonplain.single_driver.sync_callback";
constexpr std::string_view kV2Workload = "dds.ordinary.nonplain.single_driver.sync_callback";
constexpr std::string_view kV2Contract = "mw_perf.p0a_contract.v8";
constexpr std::string_view kV2ContractSha = "c8f76997156ecd6e608f0d5d4a0d756d3e5748e8b21c67895936ee004a614575";
constexpr unsigned WORD_BITS = 32;
constexpr int BITS_PER_BYTE = 8;
constexpr int BYTES_PER_WORD = 4;
constexpr size_t SHA256_BLOCK_BYTES = 64;
constexpr int SHA256_MESSAGE_WORDS = 16;
constexpr int SHA256_ROUNDS = 64;
constexpr int SHA256_SCHEDULE_LAG = 7;
constexpr int SHA256_STATE_WORDS = 8;
constexpr size_t SHA256_LENGTH_OFFSET = 56;
constexpr int SHA256_LENGTH_BYTES = 8;
constexpr int HEX_CHARS_PER_WORD = 8;
constexpr size_t SHA256_DIGEST_HEX_CHARS = 64;
constexpr int HEX_CHARS_PER_BYTE = 2;
constexpr int NONCE_BYTES = 16;
constexpr size_t MAX_IDENTIFIER_CHARS = 128;
constexpr size_t MAX_ENV_NAME_CHARS = 128;
constexpr size_t MAX_ENV_ENTRIES = 128;
constexpr size_t MAX_ENV_BYTES = 65536;
constexpr size_t MAX_CONTRACT_STRING_CHARS = 4096;
constexpr size_t MAX_COMMAND_ARGS = 4096;
constexpr size_t MAX_COMMAND_BYTES = 1024 * 1024;
constexpr size_t MAX_TOKEN_CHARS = 32;
constexpr size_t MIN_ABSOLUTE_PATH_CHARS = 2;
constexpr size_t STAGE_SEQUENCE_DIGITS = 8;
constexpr uint64_t MAX_TIMEOUT_MS = 86400000;
constexpr uint64_t MAX_PHASE_TIMEOUT_MS = 300000;
constexpr size_t RUNTIME_IMAGE_FIELDS = 5;
constexpr size_t IMAGE_FIELD_SOURCE = 2;
constexpr size_t IMAGE_FIELD_PATH = 3;
constexpr size_t IMAGE_FIELD_SHA = 4;
constexpr size_t V2_RUNTIME_IMAGE_COUNT = 5;
// /proc/<pid>/stat: fields after "comm) " start at field 3; ppid is field 4, starttime field 22.
constexpr size_t PROC_STAT_COMM_SUFFIX_CHARS = 2;
constexpr int PROC_STAT_FIRST_FIELD = 3;
constexpr int PROC_STAT_PPID_FIELD = 4;
constexpr int PROC_STAT_START_TIME_FIELD = 22;
constexpr size_t MAPS_PERMISSION_EXEC_INDEX = 2;
constexpr long FALLBACK_OPEN_MAX = 65536;
constexpr long MAX_FDS_TO_CLOSE = 1048576;
constexpr mode_t GROUP_WORLD_WRITE_BITS = 022;
constexpr mode_t GROUP_WORLD_ACCESS_BITS = 077;
constexpr mode_t ANY_EXECUTE_BITS = 0111;
constexpr mode_t PRIVATE_DIRECTORY_MODE = 0700;
// ustar header layout (POSIX.1-1988).
constexpr size_t TAR_BLOCK_SIZE = 512;
constexpr size_t TAR_END_OF_ARCHIVE_BYTES = 2 * TAR_BLOCK_SIZE;
constexpr size_t TAR_NAME_MAX_CHARS = 99;
constexpr size_t TAR_MODE_OFFSET = 100;
constexpr size_t TAR_UID_OFFSET = 108;
constexpr size_t TAR_GID_OFFSET = 116;
constexpr size_t TAR_SIZE_OFFSET = 124;
constexpr size_t TAR_MTIME_OFFSET = 136;
constexpr size_t TAR_CHECKSUM_OFFSET = 148;
constexpr size_t TAR_CHECKSUM_NUL_OFFSET = 154;
constexpr size_t TAR_CHECKSUM_SPACE_OFFSET = 155;
constexpr size_t TAR_TYPEFLAG_OFFSET = 156;
constexpr size_t TAR_MAGIC_OFFSET = 257;
constexpr size_t TAR_MAGIC_LENGTH = 5;
constexpr size_t TAR_VERSION_OFFSET = TAR_MAGIC_OFFSET + TAR_MAGIC_LENGTH + 1;
constexpr size_t TAR_VERSION_LENGTH = 2;
constexpr size_t TAR_SHORT_FIELD_SIZE = 8;
constexpr size_t TAR_LONG_FIELD_SIZE = 12;
constexpr uint64_t TAR_MEMBER_MODE = 0600;
constexpr size_t COPY_BUFFER_BYTES = 65536;
constexpr int EXIT_SETUP_FAILURE = 2;
constexpr int CHILD_EXIT_SETUP_FAILED = 126;
constexpr int CHILD_EXIT_EXEC_FAILED = 127;
constexpr int START_TICKS_ATTEMPTS = 100;
constexpr std::chrono::milliseconds REAP_POLL_INTERVAL(5);
constexpr std::chrono::milliseconds SCAN_SETTLE_DELAY(20);
constexpr unsigned HEX_BASE = 16;
constexpr unsigned OCTAL_BASE = 8;
constexpr size_t JSON_UNICODE_ESCAPE_DIGITS = 4;
using Deadline = std::chrono::steady_clock::time_point;
volatile sig_atomic_t g_forwarded_signal = 0;
bool g_protocol_v2 = false;
std::string g_trust_registration_id;
std::string g_trust_registration_sha;

// Writes the lowest `digits` digits of v in `base` (at most 16), zero padded; returns the end of the digits.
char* WriteDigits(char* out, uint64_t v, size_t digits, unsigned base)
{
    static constexpr std::string_view DIGIT_CHARS = "0123456789abcdef";
    for (size_t i = digits; i > 0; --i) {
        out[i - 1] = DIGIT_CHARS[v % base];
        v /= base;
    }
    return out + digits;
}

bool Expired(Deadline deadline)
{
    return std::chrono::steady_clock::now() >= deadline;
}

void ForwardSignal(int signalNumber)
{
    g_forwarded_signal = signalNumber;
}

struct Sha256 {
    uint32_t h[8]{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint64_t bits = 0;
    std::array<unsigned char, SHA256_BLOCK_BYTES> buf{};
    size_t used = 0;
    static uint32_t R(uint32_t x, unsigned n) { return (x >> n) | (x << (WORD_BITS - n)); }
    void Block(const unsigned char* p)
    {
        static constexpr uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[SHA256_ROUNDS];
        for (int i = 0; i < SHA256_MESSAGE_WORDS; ++i) {
            w[i] = 0;
            for (int byte = 0; byte < BYTES_PER_WORD; ++byte) {
                w[i] = (w[i] << BITS_PER_BYTE) | p[i * BYTES_PER_WORD + byte];
            }
        }
        for (int i = SHA256_MESSAGE_WORDS; i < SHA256_ROUNDS; ++i) {
            uint32_t a = R(w[i - 15], 7) ^ R(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t b = R(w[i - 2], 17) ^ R(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - SHA256_MESSAGE_WORDS] + a + w[i - SHA256_SCHEDULE_LAG] + b;
        }
        uint32_t a = h[0];
        uint32_t b = h[1];
        uint32_t c = h[2];
        uint32_t d = h[3];
        uint32_t e = h[4];
        uint32_t f = h[5];
        uint32_t g = h[6];
        uint32_t q = h[7];
        for (int i = 0; i < SHA256_ROUNDS; ++i) {
            uint32_t s1 = R(e, 6) ^ R(e, 11) ^ R(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = q + s1 + ch + k[i] + w[i];
            uint32_t s0 = R(a, 2) ^ R(a, 13) ^ R(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = s0 + maj;
            q = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        const uint32_t working[SHA256_STATE_WORDS] = {a, b, c, d, e, f, g, q};
        for (int i = 0; i < SHA256_STATE_WORDS; ++i) {
            h[i] += working[i];
        }
    }
    void Add(const void* data, size_t n)
    {
        auto* p = static_cast<const unsigned char*>(data);
        bits += uint64_t(n) * BITS_PER_BYTE;
        while (n) {
            size_t z = std::min(n, SHA256_BLOCK_BYTES - used);
            std::copy_n(p, z, buf.data() + used);
            used += z;
            p += z;
            n -= z;
            if (used == SHA256_BLOCK_BYTES) {
                Block(buf.data());
                used = 0;
            }
        }
    }
    std::string Final()
    {
        uint64_t nbits = bits;
        unsigned char one = 0x80;
        Add(&one, 1);
        unsigned char zero = 0;
        while (used != SHA256_LENGTH_OFFSET) {
            Add(&zero, 1);
        }
        unsigned char len[SHA256_LENGTH_BYTES];
        for (int i = 0; i < SHA256_LENGTH_BYTES; ++i) {
            len[SHA256_LENGTH_BYTES - 1 - i] = static_cast<unsigned char>(nbits >> (i * BITS_PER_BYTE));
        }
        Add(len, SHA256_LENGTH_BYTES);
        char out[SHA256_DIGEST_HEX_CHARS + 1];
        for (int i = 0; i < SHA256_STATE_WORDS; ++i) {
            static_cast<void>(WriteDigits(out + i * HEX_CHARS_PER_WORD, h[i], HEX_CHARS_PER_WORD, HEX_BASE));
        }
        return std::string(out, SHA256_DIGEST_HEX_CHARS);
    }
};

std::string Hash(const std::string& s)
{
    Sha256 h;
    h.Add(s.data(), s.size());
    return h.Final();
}
bool WriteAll(int fd, const void* data, size_t n, Deadline deadline = Deadline::max())
{
    auto* p = static_cast<const char*>(data);
    while (n) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            return false;
        }
        ssize_t z = write(fd, p, n);
        if (z < 0 && errno == EINTR) {
            continue;
        }
        if (z <= 0) {
            return false;
        }
        p += z;
        n -= size_t(z);
    }
    return true;
}
std::string HashFd(int fd, bool* ok, std::string* bytes = nullptr, Deadline deadline = Deadline::max())
{
    Sha256 h;
    char b[65536];
    if (lseek(fd, 0, SEEK_SET) < 0) {
        *ok = false;
        return {};
    }
    for (;;) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            *ok = false;
            return {};
        }
        ssize_t n = read(fd, b, sizeof b);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            *ok = false;
            return {};
        }
        if (!n) {
            break;
        }
        h.Add(b, size_t(n));
        if (bytes) {
            bytes->append(b, size_t(n));
        }
    }
    *ok = true;
    return h.Final();
}
std::string J(std::string_view s)
{
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '\"' || c == '\\') {
            o += '\\';
            o += char(c);
        } else if (c == '\n') {
            o += "\\n";
        } else if (c == '\r') {
            o += "\\r";
        } else if (c == '\t') {
            o += "\\t";
        } else if (c < 0x20) {
            char b[JSON_UNICODE_ESCAPE_DIGITS];
            static_cast<void>(WriteDigits(b, c, JSON_UNICODE_ESCAPE_DIGITS, HEX_BASE));
            o += "\\u";
            o.append(b, JSON_UNICODE_ESCAPE_DIGITS);
        } else {
            o += char(c);
        }
    }
    return o + '\"';
}
bool Ascii(const std::string& s, size_t maximum)
{
    return !s.empty() && s.size() <= maximum &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}
bool SafeId(const std::string& s)
{
    if (!Ascii(s, MAX_IDENTIFIER_CHARS)) {
        return false;
    }
    for (unsigned char c : s) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == ':' || c == '-')) {
            return false;
        }
    }
    return true;
}
bool Hex64(const std::string& s)
{
    return s.size() == SHA256_DIGEST_HEX_CHARS &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool EnvName(const std::string& s)
{
    if (!Ascii(s, MAX_ENV_NAME_CHARS) || (!isalpha(static_cast<unsigned char>(s[0])) && s[0] != '_')) {
        return false;
    }
    return std::all_of(s.begin() + 1, s.end(), [](unsigned char c) { return isalnum(c) || c == '_'; });
}
bool ParseU64(const std::string& s, uint64_t* out)
{
    if (s.empty() || s[0] == '-') {
        return false;
    }
    char* e = nullptr;
    errno = 0;
    auto v = strtoull(s.c_str(), &e, 10);
    if (errno || *e) {
        return false;
    }
    *out = v;
    return true;
}
void Reason(std::vector<std::string>* r, const std::string& s)
{
    if (std::find(r->begin(), r->end(), s) == r->end()) {
        r->push_back(s);
    }
}

struct RuntimeImage {
    std::string role;
    std::string name;
    std::string source;
    std::string path;
    std::string sha;
    int fd = -1;
    struct stat identity {};
};
struct Request {
    std::string root;
    std::string run;
    std::string cap;
    std::string path;
    std::string gen;
    std::string topo;
    std::string mode;
    std::string challenge;
    std::string protocol;
    std::string role;
    std::string campaign;
    std::string fault;
    std::string contract;
    std::string contract_sha;
    std::string workload;
    std::string trust_registration;
    std::string trust_registration_sha;
    bool exact = false;
    uint64_t timeout = 0;
    uint64_t ready_timeout = 30000;
    uint64_t completion_timeout = 30000;
    std::vector<std::string> env;
    std::vector<std::string> argv;
    std::vector<RuntimeImage> images;
};
std::string RuntimeImagesJson(const std::vector<RuntimeImage>& images)
{
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < images.size(); ++i) {
        if (i) {
            o << ',';
        }
        o << "{\"name\":" << J(images[i].name) << ",\"path\":" << J(images[i].path) << ",\"role\":" << J(images[i].role)
          << ",\"sha256\":" << J(images[i].sha) << ",\"source\":" << J(images[i].source) << '}';
    }
    o << ']';
    return o.str();
}
bool Parse(int argc, char** argv, Request* r, std::string* why)
{
    std::set<std::string> seen;
    bool command = false;
    std::string declaredProtocol;
    int optionIndex = 1;
    while (optionIndex < argc) {
        const std::string option = argv[optionIndex++];
        if (option == "--") {
            break;
        }
        if (option == "--protocol" && optionIndex < argc) {
            declaredProtocol = argv[optionIndex];
        }
        if (option == "--env" || option.rfind("--", 0) == 0) {
            ++optionIndex; // skip the option value
        }
    }
    const std::set<std::string> v2OnlyOptions = {"--role",
                                                 "--campaign-id",
                                                 "--fault",
                                                 "--contract-id",
                                                 "--contract-sha256",
                                                 "--workload-id",
                                                 "--ready-timeout-ms",
                                                 "--completion-timeout-ms",
                                                 "--runtime-image",
                                                 "--trust-registration-id",
                                                 "--trust-registration-sha256"};
    size_t bytes = 0;
    int i = 1;
    while (i < argc) {
        std::string a = argv[i++];
        if (!Ascii(a, MAX_CONTRACT_STRING_CHARS)) {
            *why = "invalid_contract_string";
            return false;
        }
        if (command) {
            bytes += a.size() + 1;
            if (r->argv.size() >= MAX_COMMAND_ARGS || bytes > MAX_COMMAND_BYTES) {
                *why = "invalid_command_size";
                return false;
            }
            r->argv.push_back(a);
            continue;
        }
        if (a == "--") {
            command = true;
            continue;
        }
        if (a == "--env") {
            if (i == argc || !Ascii(argv[i], MAX_CONTRACT_STRING_CHARS)) {
                *why = "missing_env_name";
                return false;
            }
            r->env.push_back(argv[i++]);
            continue;
        }
        if (a.rfind("--", 0) != 0 || i == argc) {
            *why = "invalid_arguments";
            return false;
        }
        if (a != "--runtime-image" && !seen.insert(a).second) {
            *why = "duplicate_option";
            return false;
        }
        std::string v = argv[i++];
        if (v2OnlyOptions.count(a) != 0 && declaredProtocol != "v2") {
            *why = "unknown_option";
            return false;
        }
        if (!Ascii(v, MAX_CONTRACT_STRING_CHARS)) {
            *why = "invalid_contract_string";
            return false;
        }
        if (a == "--run-root") {
            r->root = v;
        } else if (a == "--run-id") {
            r->run = v;
        } else if (a == "--capability-id") {
            r->cap = v;
        } else if (a == "--path-id") {
            r->path = v;
        } else if (a == "--request-challenge") {
            r->challenge = v;
        } else if (a == "--topology-generation") {
            r->gen = v;
        } else if (a == "--topology-sha256") {
            r->topo = v;
        } else if (a == "--trace-mode") {
            r->mode = v;
        } else if (a == "--exact-required") {
            if (v == "true") {
                r->exact = true;
            } else if (v == "false") {
                r->exact = false;
            } else {
                *why = "invalid_exact_required";
                return false;
            }
        } else if (a == "--timeout-ms") {
            if (!ParseU64(v, &r->timeout) || r->timeout < 1 || r->timeout > MAX_TIMEOUT_MS) {
                *why = "invalid_timeout";
                return false;
            }
        } else if (a == "--protocol") {
            r->protocol = v;
        } else if (a == "--role") {
            r->role = v;
        } else if (a == "--campaign-id") {
            r->campaign = v;
        } else if (a == "--fault") {
            r->fault = v;
        } else if (a == "--contract-id") {
            r->contract = v;
        } else if (a == "--contract-sha256") {
            r->contract_sha = v;
        } else if (a == "--trust-registration-id") {
            r->trust_registration = v;
        } else if (a == "--trust-registration-sha256") {
            r->trust_registration_sha = v;
        } else if (a == "--workload-id") {
            r->workload = v;
        } else if (a == "--ready-timeout-ms") {
            if (!ParseU64(v, &r->ready_timeout) || r->ready_timeout < 1 || r->ready_timeout > MAX_PHASE_TIMEOUT_MS) {
                *why = "invalid_ready_timeout";
                return false;
            }
        } else if (a == "--completion-timeout-ms") {
            if (!ParseU64(v, &r->completion_timeout) || r->completion_timeout < 1 ||
                r->completion_timeout > MAX_PHASE_TIMEOUT_MS) {
                *why = "invalid_completion_timeout";
                return false;
            }
        } else if (a == "--runtime-image") {
            std::array<std::string, RUNTIME_IMAGE_FIELDS> parts{};
            size_t begin = 0;
            for (size_t n = 0; n < parts.size(); ++n) {
                size_t end = v.find('|', begin);
                if (n + 1 == parts.size()) {
                    end = std::string::npos;
                }
                if (end == std::string::npos && n + 1 != parts.size()) {
                    *why = "invalid_runtime_image";
                    return false;
                }
                parts[n] = v.substr(begin, end == std::string::npos ? end : end - begin);
                begin = end == std::string::npos ? v.size() : end + 1;
            }
            if (!SafeId(parts[0]) || !SafeId(parts[1]) ||
                (parts[IMAGE_FIELD_SOURCE] != "exe" && parts[IMAGE_FIELD_SOURCE] != "maps") ||
                parts[IMAGE_FIELD_PATH].empty() || !Hex64(parts[IMAGE_FIELD_SHA])) {
                *why = "invalid_runtime_image";
                return false;
            }
            r->images.push_back({parts[0],
                                 parts[1],
                                 parts[IMAGE_FIELD_SOURCE],
                                 parts[IMAGE_FIELD_PATH],
                                 parts[IMAGE_FIELD_SHA],
                                 -1,
                                 {}});
        } else {
            *why = "unknown_option";
            return false;
        }
    }
    if (!command || r->argv.empty()) {
        *why = "missing_command";
        return false;
    }
    if (!SafeId(r->run) || !SafeId(r->cap) || !SafeId(r->path) || !SafeId(r->gen)) {
        *why = "invalid_identifier";
        return false;
    }
    if (!Hex64(r->topo)) {
        *why = "invalid_topology_hash";
        return false;
    }
    if (!Hex64(r->challenge)) {
        *why = "invalid_request_challenge";
        return false;
    }
    if (r->mode != "off" && r->mode != "sampled" && r->mode != "full") {
        *why = "invalid_trace_mode";
        return false;
    }
    if (r->timeout == 0) {
        *why = "missing_timeout";
        return false;
    }
    if (r->exact && r->mode != "full") {
        *why = "exact_requires_full_trace";
        return false;
    }
    if (!r->protocol.empty() && r->protocol != "v1" && r->protocol != "v2") {
        *why = "invalid_protocol";
        return false;
    }
    g_protocol_v2 = r->protocol == "v2";
    if (g_protocol_v2) {
        if (r->role != kV2Role || !SafeId(r->campaign) || r->fault != "none" || r->cap != kV2Capability ||
            r->contract != kV2Contract || r->contract_sha != kV2ContractSha || r->workload != kV2Workload ||
            !SafeId(r->trust_registration) || !Hex64(r->trust_registration_sha) ||
            r->images.size() != V2_RUNTIME_IMAGE_COUNT || !r->exact || r->mode != "full") {
            *why = r->role != kV2Role
                       ? "unsupported_role"
                       : (r->fault != "none" ? "unsupported_fault_role" : "v2_contract_binding_mismatch");
            return false;
        }
        std::set<std::string> imageKeys;
        for (const auto& image : r->images) {
            if (!imageKeys.insert(image.role + "|" + image.name).second) {
                *why = "runtime_image_collision";
                return false;
            }
        }
        const std::array<std::pair<std::string_view, std::string_view>, 5> layout{
            {{"sut", "exe"}, {"extension", "maps"}, {"fastdds", "maps"}, {"fastcdr", "maps"}, {"cpp_runtime", "maps"}}};
        if (!std::equal(r->images.begin(), r->images.end(), layout.begin(),
                        [](const RuntimeImage& image, const auto& expected) {
                            return image.role == expected.first && image.source == expected.second;
                        })) {
            *why = "runtime_image_order_mismatch";
            return false;
        }
        g_trust_registration_id = r->trust_registration;
        g_trust_registration_sha = r->trust_registration_sha;
        if (r->images[0].path != r->argv[0]) {
            *why = "runtime_executable_path_mismatch";
            return false;
        }
    }
    if (r->env.size() > MAX_ENV_ENTRIES) {
        *why = "invalid_env_allowlist";
        return false;
    }
    std::set<std::string> names;
    size_t envBytes = 0;
    // v1 names the variables to pass; their values are read once here, so the
    // canonical request and the child see exactly the validated values.
    std::vector<std::string> assignments;
    for (const auto& n : r->env) {
        const size_t equal = n.find('=');
        const std::string name = g_protocol_v2 && equal != std::string::npos ? n.substr(0, equal) : n;
        const char* v =
            g_protocol_v2 ? (equal == std::string::npos ? nullptr : n.c_str() + equal + 1) : getenv(n.c_str());
        if (!EnvName(name) || name.rfind("MW_PERF_", 0) == 0 || name.rfind("IBMW_", 0) == 0 ||
            !names.insert(name).second || v == nullptr || !Ascii(v, MAX_CONTRACT_STRING_CHARS) ||
            (envBytes += name.size() + strlen(v) + 1) > MAX_ENV_BYTES) {
            *why = "invalid_env_allowlist";
            return false;
        }
        assignments.push_back(name + "=" + v);
    }
    r->env = std::move(assignments);
    return true;
}
std::string CanonicalRequest(const Request& r)
{
    std::ostringstream o;
    o << "{\"argv\":[";
    for (size_t i = 0; i < r.argv.size(); ++i) {
        if (i) {
            o << ',';
        }
        o << J(r.argv[i]);
    }
    o << ']';
    if (g_protocol_v2) {
        o << ",\"campaign_id\":" << J(r.campaign);
    }
    o << ",\"capability_id\":" << J(r.cap);
    if (g_protocol_v2) {
        o << ",\"capture_role\":" << J(r.role) << ",\"completion_timeout_ms\":" << r.completion_timeout;
    }
    o << ",\"env\":[";
    for (size_t i = 0; i < r.env.size(); ++i) {
        if (i) {
            o << ',';
        }
        o << J(r.env[i]);
    }
    o << "],\"exact_required\":" << (r.exact ? "true" : "false");
    if (g_protocol_v2) {
        o << ",\"fault\":" << J(r.fault);
    }
    o << ",\"path_id\":" << J(r.path);
    if (g_protocol_v2) {
        o << ",\"protocol\":\"mw_perf.ohos_remote_capture.request.v2\""
          << ",\"ready_timeout_ms\":" << r.ready_timeout << ",\"registration_contract\":{\"id\":" << J(r.contract)
          << ",\"sha256\":" << J(r.contract_sha) << '}';
    }
    o << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run) << ",\"run_root\":" << J(r.root);
    if (g_protocol_v2) {
        o << ",\"runtime_images\":" << RuntimeImagesJson(r.images);
    }
    o << ",\"timeout_ms\":" << r.timeout << ",\"topology_generation\":" << J(r.gen)
      << ",\"topology_sha256\":" << J(r.topo) << ",\"trace_mode\":" << J(r.mode);
    if (g_protocol_v2) {
        o << ",\"trust_registration\":{\"id\":" << J(r.trust_registration)
          << ",\"sha256\":" << J(r.trust_registration_sha) << '}';
    }
    if (g_protocol_v2) {
        o << ",\"workload_id\":" << J(r.workload);
    }
    o << '}';
    return o.str();
}
bool ProcStart(pid_t pid, uint64_t* out)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    getline(f, s);
    auto p = s.rfind(')');
    if (!f || p == std::string::npos) {
        return false;
    }
    std::istringstream in(s.substr(p + PROC_STAT_COMM_SUFFIX_CHARS));
    std::string x;
    for (int field = PROC_STAT_FIRST_FIELD; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        if (!(in >> x)) {
            return false;
        }
        if (field == PROC_STAT_START_TIME_FIELD) {
            return ParseU64(x, out);
        }
    }
    return false;
}
bool ReceiveAuthenticatedMarker(int fd, char expected, pid_t pid, uint64_t ticks, std::string* failure)
{
    char marker = 0;
    iovec vector{&marker, sizeof marker};
    std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    ssize_t count = -1;
    do {
        count = recvmsg(fd, &message, 0);
    } while (count < 0 && errno == EINTR);
    if (count != 1 || marker != expected || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
        *failure = "malformed";
        return false;
    }
    const cmsghdr* credentials = CMSG_FIRSTHDR(&message);
    if (credentials == nullptr || credentials->cmsg_level != SOL_SOCKET || credentials->cmsg_type != SCM_CREDENTIALS ||
        credentials->cmsg_len != CMSG_LEN(sizeof(ucred))) {
        *failure = "credentials_missing";
        return false;
    }
    ucred sender{};
    std::copy_n(reinterpret_cast<const unsigned char*>(CMSG_DATA(credentials)), sizeof sender,
                reinterpret_cast<unsigned char*>(&sender));
    uint64_t observedTicks = 0;
    if (sender.pid != pid || !ProcStart(pid, &observedTicks) || observedTicks != ticks) {
        *failure = "sender_identity_mismatch";
        return false;
    }
    return true;
}
int PollUntil(pollfd* descriptor, std::chrono::steady_clock::time_point deadline)
{
    for (;;) {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            return 0;
        }
        const int result = poll(descriptor, 1, static_cast<int>(remaining));
        if (result >= 0 || errno != EINTR) {
            return result;
        }
    }
}
struct ProcessIdentity {
    pid_t pid = -1;
    pid_t ppid = -1;
    uint64_t start = 0;
};
bool ProcIdentity(pid_t pid, ProcessIdentity* out)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    getline(f, s);
    auto p = s.rfind(')');
    if (!f || p == std::string::npos) {
        return false;
    }
    std::istringstream in(s.substr(p + PROC_STAT_COMM_SUFFIX_CHARS));
    std::string value;
    pid_t parent = -1;
    uint64_t start = 0;
    for (int field = PROC_STAT_FIRST_FIELD; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        if (!(in >> value)) {
            return false;
        }
        if (field == PROC_STAT_PPID_FIELD) {
            char* end = nullptr;
            const long parsed = strtol(value.c_str(), &end, 10);
            if (*end || parsed < 0 || parsed > INT_MAX) {
                return false;
            }
            parent = static_cast<pid_t>(parsed);
        }
        if (field == PROC_STAT_START_TIME_FIELD && !ParseU64(value, &start)) {
            return false;
        }
    }
    *out = {pid, parent, start};
    return start != 0;
}
bool DiscoverDescendants(pid_t leader, std::map<pid_t, uint64_t>* known)
{
    DIR* d = opendir("/proc");
    if (!d) {
        return false;
    }
    std::vector<ProcessIdentity> processes;
    while (auto* e = readdir(d)) {
        if (!isdigit(static_cast<unsigned char>(e->d_name[0]))) {
            continue;
        }
        char* end = nullptr;
        const long parsed = strtol(e->d_name, &end, 10);
        ProcessIdentity identity;
        if (*end == '\0' && parsed > 1 && parsed <= INT_MAX && ProcIdentity(static_cast<pid_t>(parsed), &identity)) {
            processes.push_back(identity);
        }
    }
    (void)closedir(d);
    bool changed = true;
    bool descendant = false;
    while (changed) {
        changed = false;
        for (const auto& process : processes) {
            if (process.pid == leader || known->count(process.pid)) {
                continue;
            }
            if (process.ppid == leader || process.ppid == getpid() || known->count(process.ppid)) {
                (*known)[process.pid] = process.start;
                changed = true;
                descendant = true;
            }
        }
    }
    return descendant;
}
bool IdentityAlive(pid_t pid, uint64_t start)
{
    uint64_t actual = 0;
    return pid > 1 && ProcStart(pid, &actual) && actual == start;
}
// leader is only read by the test-hook build.
void SignalIdentities(const std::map<pid_t, uint64_t>& known, int signal, [[maybe_unused]] pid_t leader,
                      std::vector<std::string>* reasons)
{
    for (const auto& [pid, start] : known) {
        if (!IdentityAlive(pid, start)) {
            continue;
        }
#if defined(IBMW_CAPTURE_TEST_HOOKS)
        if (signal == SIGKILL && pid != leader &&
            getenv("IBMW_CAPTURE_INJECT_DESCENDANT_SIGKILL_SURVIVOR") != nullptr) {
            continue;
        }
#endif
        if (kill(pid, signal) != 0 && errno != ESRCH) {
            Reason(reasons, "kill_failed");
        }
    }
}
bool ReapNonblocking(pid_t leader, int* leaderStatus, bool* leaderReaped, bool* adoptedReaped,
                     std::vector<std::string>* reasons)
{
    bool hadChild = false;
    for (;;) {
        int status = 0;
        pid_t child = waitpid(-1, &status, WNOHANG);
        if (child > 0) {
            hadChild = true;
            if (child == leader) {
                *leaderStatus = status;
                *leaderReaped = true;
            } else {
                *adoptedReaped = true;
            }
            continue;
        }
        if (child == 0 || (child < 0 && errno == ECHILD)) {
            return hadChild;
        }
        if (errno == EINTR) {
            continue;
        }
        Reason(reasons, "waitpid_failed");
        return hadChild;
    }
}
bool SignalLeaderGroup(pid_t pid, uint64_t start, int signal, std::vector<std::string>* reasons)
{
#if defined(IBMW_CAPTURE_TEST_HOOKS)
    if (getenv("IBMW_CAPTURE_INJECT_LEADER_IDENTITY_MISMATCH") != nullptr) {
        return false;
    }
#endif
    if (!IdentityAlive(pid, start)) {
        return false;
    }
    if (kill(-pid, signal) == 0 || errno == ESRCH) {
        return true;
    }
    Reason(reasons, "kill_failed");
    return false;
}
bool CloseOtherFds(int keep1, int keep2, int keep3, const std::vector<int>& extras = {})
{
    long maximum = sysconf(_SC_OPEN_MAX);
    if (maximum < 0) {
        maximum = FALLBACK_OPEN_MAX;
    }
    maximum = std::min<long>(maximum, MAX_FDS_TO_CLOSE);
    for (int fd = 3; fd < maximum; ++fd) {
        if (fd == keep1 || fd == keep2 || fd == keep3 || std::find(extras.begin(), extras.end(), fd) != extras.end()) {
            continue;
        }
        if (close(fd) != 0 && errno != EBADF) {
            return false;
        }
    }
    return true;
}
std::string BootId()
{
    std::ifstream f("/proc/sys/kernel/random/boot_id");
    std::string s;
    getline(f, s);
    return s;
}
int OpenAbsolute(const std::string& p, int finalFlags, Deadline deadline = Deadline::max());
bool SameStat(const struct stat& a, const struct stat& b);
std::string ProcLink(pid_t pid, const std::string& name)
{
    char buffer[PATH_MAX + 1]{};
    const ssize_t n = readlink(("/proc/" + std::to_string(pid) + "/" + name).c_str(), buffer, PATH_MAX);
    return n > 0 ? std::string(buffer, static_cast<size_t>(n)) : std::string();
}
// Parses the "major:minor" hexadecimal device field of /proc/<pid>/maps.
bool ParseDevice(const std::string& device, unsigned* majorOut, unsigned* minorOut)
{
    const char* end = device.data() + device.size();
    const auto first = std::from_chars(device.data(), end, *majorOut, HEX_BASE);
    if (first.ec != std::errc{} || first.ptr == end || *first.ptr != ':') {
        return false;
    }
    return std::from_chars(first.ptr + 1, end, *minorOut, HEX_BASE).ec == std::errc{};
}
bool ProcMapsMatch(pid_t pid, const RuntimeImage& image)
{
    std::ifstream file("/proc/" + std::to_string(pid) + "/maps");
    std::string line;
    bool matched = false;
    while (getline(file, line)) {
        std::istringstream fields(line);
        std::string addresses;
        std::string permissions;
        std::string offset;
        std::string device;
        std::string inode;
        std::string path;
        if (!(fields >> addresses >> permissions >> offset >> device >> inode) ||
            permissions.size() <= MAPS_PERMISSION_EXEC_INDEX || permissions[MAPS_PERMISSION_EXEC_INDEX] != 'x') {
            continue;
        }
        getline(fields, path);
        if (!path.empty() && path.front() == ' ') {
            path.erase(0, 1);
        }
        char* end = nullptr;
        errno = 0;
        const uint64_t observedInode = strtoull(inode.c_str(), &end, 10);
        unsigned observedMajor = 0;
        unsigned observedMinor = 0;
        const bool parsedDevice = ParseDevice(device, &observedMajor, &observedMinor);
        if (!path.empty() && !errno && end != inode.c_str() && *end == '\0' && parsedDevice &&
            observedInode == static_cast<uint64_t>(image.identity.st_ino) &&
            observedMajor == major(image.identity.st_dev) && observedMinor == minor(image.identity.st_dev)) {
            matched = true;
        }
    }
    return matched;
}
bool ProcExeMatch(pid_t pid, const RuntimeImage& image)
{
    struct stat observed {};
    return ProcLink(pid, "exe") == image.path &&
           stat(("/proc/" + std::to_string(pid) + "/exe").c_str(), &observed) == 0 &&
           SameStat(observed, image.identity);
}
bool HashDeclaredImage(const RuntimeImage& image, std::string* actual, Deadline deadline = Deadline::max())
{
    const int fd = image.fd >= 0 ? image.fd : OpenAbsolute(image.path, O_RDONLY | O_CLOEXEC, deadline);
    if (fd < 0 || lseek(fd, 0, SEEK_SET) < 0) {
        return false;
    }
    bool ok = false;
    *actual = HashFd(fd, &ok, nullptr, deadline);
    return (image.fd >= 0 || close(fd) == 0) && ok;
}
bool ValidateRuntimeImages(pid_t pid, const Request& r, const std::string* prior, Deadline deadline,
                           std::string* attestation, std::vector<std::string>* reasons)
{
    std::ostringstream json;
    json << '[';
    bool all = true;
    for (size_t i = 0; i < r.images.size(); ++i) {
        const auto& image = r.images[i];
        std::string observed;
#if defined(IBMW_CAPTURE_TEST_HOOKS)
        if (const char* delay = getenv("IBMW_CAPTURE_INJECT_RUNTIME_HASH_DELAY_MS")) {
            constexpr uint64_t MAX_INJECTED_HASH_DELAY_MS = 10000;
            uint64_t delayMs = 0;
            if (!Expired(deadline) && ParseU64(delay, &delayMs) && delayMs <= MAX_INJECTED_HASH_DELAY_MS) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            }
        }
#endif
        const bool visible = image.source == "exe" ? ProcExeMatch(pid, image) : ProcMapsMatch(pid, image);
        struct stat retained {};
        const bool identityRetained =
            image.fd >= 0 && fstat(image.fd, &retained) == 0 && SameStat(retained, image.identity);
        const bool hashed = identityRetained && HashDeclaredImage(image, &observed, deadline) &&
                            fstat(image.fd, &retained) == 0 && SameStat(retained, image.identity);
        const bool match = visible && hashed && observed == image.sha;
        all = all && match;
        if (!match) {
            Reason(reasons, image.source == "exe" ? "runtime_executable_mismatch" : "runtime_maps_mismatch");
        }
        if (i) {
            json << ',';
        }
        json << "{\"role\":" << J(image.role) << ",\"name\":" << J(image.name) << ",\"source\":" << J(image.source)
             << ",\"expected_path\":" << J(image.path) << ",\"expected_sha256\":" << J(image.sha)
             << ",\"observed_sha256\":" << J(observed) << ",\"observed_device_major\":" << major(image.identity.st_dev)
             << ",\"observed_device_minor\":" << minor(image.identity.st_dev)
             << ",\"observed_inode\":" << static_cast<uint64_t>(image.identity.st_ino)
             << ",\"visible\":" << (visible ? "true" : "false") << ",\"matched\":" << (match ? "true" : "false") << '}';
    }
    json << ']';
    *attestation = json.str();
    if (prior != nullptr && *prior != *attestation) {
        all = false;
        Reason(reasons, "runtime_images_changed_after_release");
    }
    return all;
}
short PeerShutdownEvents()
{
    short events = POLLHUP;
#if defined(POLLRDHUP)
    events = static_cast<short>(events | POLLRDHUP);
#endif
    return events;
}
bool ReceiveDrainedSeqpacketClosure(int fd, short revents)
{
    if ((revents & PeerShutdownEvents()) == 0) {
        return false;
    }
    auto receiveEof = [fd]() {
        char extra = 0;
        iovec vector{&extra, sizeof extra};
        std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
        msghdr message{};
        message.msg_iov = &vector;
        message.msg_iovlen = 1;
        message.msg_control = control.data();
        message.msg_controllen = control.size();
        ssize_t count = -1;
        do {
            count = recvmsg(fd, &message, MSG_DONTWAIT);
        } while (count < 0 && errno == EINTR);
        if (count != 0 || message.msg_flags != 0) {
            return false;
        }
        const cmsghdr* ancillary = CMSG_FIRSTHDR(&message);
        if (ancillary != nullptr && ancillary->cmsg_level == SOL_SOCKET && ancillary->cmsg_type == SCM_CREDENTIALS) {
            return false;
        }
        return ancillary == nullptr;
    };
    if (!receiveEof()) {
        return false;
    }

    pollfd drained{fd, static_cast<short>(POLLIN | PeerShutdownEvents()), 0};
    int polled = -1;
    do {
        polled = poll(&drained, 1, 0);
    } while (polled < 0 && errno == EINTR);
    if (polled != 1 || (drained.revents & PeerShutdownEvents()) == 0) {
        return false;
    }
    return receiveEof();
}
std::string Nonce()
{
    unsigned char b[NONCE_BYTES];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    size_t offset = 0;
    while (offset < sizeof(b)) {
        const ssize_t count = read(fd, b + offset, sizeof(b) - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            (void)close(fd);
            return {};
        }
        offset += static_cast<size_t>(count);
    }
    if (close(fd) != 0) {
        return {};
    }
    char x[NONCE_BYTES * HEX_CHARS_PER_BYTE + 1];
    for (int i = 0; i < NONCE_BYTES; ++i) {
        static_cast<void>(WriteDigits(x + i * HEX_CHARS_PER_BYTE, b[i], HEX_CHARS_PER_BYTE, HEX_BASE));
    }
    return std::string(x, NONCE_BYTES * HEX_CHARS_PER_BYTE);
}
int OpenAbsolute(const std::string& p, int finalFlags, Deadline deadline)
{
    if (Expired(deadline)) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (p.size() < MIN_ABSOLUTE_PATH_CHARS || p[0] != '/' || p.back() == '/') {
        return -1;
    }
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t begin = 1;
    while (begin < p.size()) {
        if (Expired(deadline)) {
            close(fd);
            errno = ETIMEDOUT;
            return -1;
        }
        size_t end = p.find('/', begin);
        bool final = end == std::string::npos;
        std::string component = p.substr(begin, final ? end : end - begin);
        if (component.empty() || component == "." || component == ".." || component.size() > NAME_MAX) {
            close(fd);
            errno = EINVAL;
            return -1;
        }
        int next =
            openat(fd, component.c_str(), (final ? finalFlags : O_RDONLY | O_DIRECTORY | O_CLOEXEC) | O_NOFOLLOW);
        int saved = errno;
        if (close(fd) != 0 && next >= 0) {
            close(next);
            return -1;
        }
        if (next < 0) {
            errno = saved;
            return -1;
        }
        fd = next;
        if (final) {
            return fd;
        }
        begin = end + 1;
    }
    close(fd);
    return -1;
}

struct File {
    std::string name;
    std::string sha;
    off_t size = 0;
    dev_t dev = 0;
    ino_t ino = 0;
    timespec mt{};
};
bool Digits(std::string_view s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return isdigit(c); });
}
bool Token(std::string_view s)
{
    return !s.empty() && s.size() <= MAX_TOKEN_CHARS &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return isalnum(c) || c == '_' || c == '-'; });
}
bool AllowedName(const std::string& n)
{
    if (g_protocol_v2 && (n == "device_completion.json" || n == "device_runtime_attestation.json")) {
        return true;
    }
    constexpr std::string_view stagePrefix = "ibmw_dds_trace.";
    constexpr std::string_view exactPrefix = "ibmw_dds_exact.";
    const bool stage = n.rfind(stagePrefix, 0) == 0;
    const std::string_view prefix = stage ? stagePrefix : exactPrefix;
    if (n.size() > TAR_NAME_MAX_CHARS || (!stage && n.rfind(exactPrefix, 0) != 0)) {
        return false;
    }
    size_t a = n.find('.', prefix.size());
    size_t b = a == std::string::npos ? a : n.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos ||
        !Digits(std::string_view(n).substr(prefix.size(), a - prefix.size())) ||
        !Token(std::string_view(n).substr(a + 1, b - a - 1))) {
        return false;
    }
    std::string_view suffix(n.data() + b + 1, n.size() - b - 1);
    if (stage && (suffix == "meta.json" || suffix == "seal.json")) {
        return true;
    }
    if (!stage) {
        return suffix == "exact.meta.json" || suffix == "exact.seal.json" || suffix == "ibce";
    }
    size_t dot = suffix.find('.');
    return dot == STAGE_SEQUENCE_DIGITS && Digits(suffix.substr(0, dot)) && suffix.substr(dot + 1) == "ibct";
}
bool WriteCaptureFile(int dirfd, const std::string& name, const std::string& data, Deadline deadline = Deadline::max())
{
    const int fd = openat(dirfd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    const bool ok = WriteAll(fd, data.data(), data.size(), deadline) && !Expired(deadline) && fdatasync(fd) == 0 &&
                    !Expired(deadline) && close(fd) == 0;
    if (!ok) {
        unlinkat(dirfd, name.c_str(), 0);
    }
    return ok;
}
bool SameStat(const struct stat& a, const struct stat& b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec;
}
std::vector<File> Scan(int dfd, std::vector<std::string>* reasons, Deadline deadline = Deadline::max())
{
    std::vector<File> out;
    uint64_t total = 0;
    size_t entries = 0;
    int scanfd = openat(dfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = scanfd < 0 ? nullptr : fdopendir(scanfd);
    if (!d) {
        if (scanfd >= 0) {
            close(scanfd);
        }
        Reason(reasons, "scan_failed");
        return out;
    }
    while (auto* e = readdir(d)) {
        if (Expired(deadline)) {
            Reason(reasons, "timeout");
            break;
        }
        std::string n = e->d_name;
        if (n == "." || n == "..") {
            continue;
        }
        if (++entries > kMaxEntries) {
            Reason(reasons, "too_many_entries");
            break;
        }
        struct stat a {
        }, b{}, c{};
        if (fstatat(dfd, n.c_str(), &a, AT_SYMLINK_NOFOLLOW)) {
            Reason(reasons, "entry_stat_failed");
            continue;
        }
        if (!AllowedName(n)) {
            Reason(reasons, n.ends_with(".part") ? "part_file" : "invalid_filename");
            continue;
        }
        if (!S_ISREG(a.st_mode)) {
            Reason(reasons, S_ISLNK(a.st_mode) ? "symlink" : "special_file");
            continue;
        }
        if (a.st_nlink != 1) {
            Reason(reasons, "hardlink");
            continue;
        }
        if (a.st_uid != getuid()) {
            Reason(reasons, "wrong_owner");
            continue;
        }
        if (a.st_mode & GROUP_WORLD_WRITE_BITS) {
            Reason(reasons, "writable_by_group_or_world");
            continue;
        }
        if (a.st_size < 0 || uint64_t(a.st_size) > kMaxMember || total > kMaxArchive - uint64_t(a.st_size)) {
            Reason(reasons, "source_size_limit");
            continue;
        }
        int fd = openat(dfd, n.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            Reason(reasons, "entry_open_failed");
            continue;
        }
        bool ok = false;
        std::string sha = HashFd(fd, &ok, nullptr, deadline);
        if (!ok && errno == ETIMEDOUT) {
            Reason(reasons, "timeout");
        }
        bool stable = fstat(fd, &b) == 0 && SameStat(a, b) && ok && fstat(fd, &c) == 0 && SameStat(b, c);
        if (close(fd) != 0) {
            stable = false;
        }
        if (!stable) {
            Reason(reasons, "entry_mutated");
            continue;
        }
        total += uint64_t(b.st_size);
        out.push_back({n, sha, b.st_size, b.st_dev, b.st_ino, b.st_mtim});
    }
    if (closedir(d) != 0) {
        Reason(reasons, "scan_close_failed");
    }
    std::sort(out.begin(), out.end(), [](const File& a, const File& b) { return a.name < b.name; });
    return out;
}
bool SameScans(const std::vector<File>& a, const std::vector<File>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].size != b[i].size || a[i].dev != b[i].dev || a[i].ino != b[i].ino ||
            a[i].mt.tv_sec != b[i].mt.tv_sec || a[i].mt.tv_nsec != b[i].mt.tv_nsec || a[i].sha != b[i].sha) {
            return false;
        }
    }
    return true;
}
std::string TreeHash(const std::vector<File>& fs)
{
    Sha256 h;
    for (const auto& f : fs) {
        h.Add(f.name.data(), f.name.size());
        char z = 0;
        h.Add(&z, 1);
        auto size = std::to_string(f.size);
        h.Add(size.data(), size.size());
        h.Add(&z, 1);
        h.Add(f.sha.data(), f.sha.size());
        char nl = '\n';
        h.Add(&nl, 1);
    }
    return h.Final();
}
// Writes v as a zero-padded octal field of n - 1 digits and a NUL; false if it does not fit.
bool Octal(char* p, size_t n, uint64_t v)
{
    const size_t digits = n - 1;
    uint64_t rest = v;
    for (size_t i = 0; i < digits; ++i) {
        rest /= OCTAL_BASE;
    }
    if (rest != 0) {
        return false;
    }
    *WriteDigits(p, v, digits, OCTAL_BASE) = '\0';
    return true;
}
bool TarHeader(int fd, const std::string& name, uint64_t size, Deadline deadline)
{
    std::array<char, TAR_BLOCK_SIZE> h{};
    // The ustar name field holds 100 bytes; keep a terminating NUL.
    if (name.empty() || name.size() > TAR_NAME_MAX_CHARS) {
        return false;
    }
    std::copy_n(name.data(), name.size(), h.data());
    const bool fieldsFit = Octal(h.data() + TAR_MODE_OFFSET, TAR_SHORT_FIELD_SIZE, TAR_MEMBER_MODE) &&
                           Octal(h.data() + TAR_UID_OFFSET, TAR_SHORT_FIELD_SIZE, 0) &&
                           Octal(h.data() + TAR_GID_OFFSET, TAR_SHORT_FIELD_SIZE, 0) &&
                           Octal(h.data() + TAR_SIZE_OFFSET, TAR_LONG_FIELD_SIZE, size) &&
                           Octal(h.data() + TAR_MTIME_OFFSET, TAR_LONG_FIELD_SIZE, 0);
    if (!fieldsFit) {
        return false;
    }
    std::fill_n(h.data() + TAR_CHECKSUM_OFFSET, TAR_SHORT_FIELD_SIZE, ' ');
    h[TAR_TYPEFLAG_OFFSET] = '0';
    std::copy_n("ustar", TAR_MAGIC_LENGTH, h.data() + TAR_MAGIC_OFFSET);
    h[TAR_MAGIC_OFFSET + TAR_MAGIC_LENGTH] = 0;
    std::copy_n("00", TAR_VERSION_LENGTH, h.data() + TAR_VERSION_OFFSET);
    unsigned sum = 0;
    for (unsigned char c : h) {
        sum += c;
    }
    // Fits: 512 bytes of at most 255 each stay below 8^6, so six octal digits suffice.
    static_cast<void>(
        WriteDigits(h.data() + TAR_CHECKSUM_OFFSET, sum, TAR_CHECKSUM_NUL_OFFSET - TAR_CHECKSUM_OFFSET, OCTAL_BASE));
    h[TAR_CHECKSUM_NUL_OFFSET] = 0;
    h[TAR_CHECKSUM_SPACE_OFFSET] = ' ';
    return WriteAll(fd, h.data(), h.size(), deadline);
}
bool TarEntry(int fd, const std::string& name, const std::string& data, Deadline deadline)
{
    if (!TarHeader(fd, name, data.size(), deadline) || !WriteAll(fd, data.data(), data.size(), deadline)) {
        return false;
    }
    std::array<char, TAR_BLOCK_SIZE> z{};
    size_t pad = (TAR_BLOCK_SIZE - data.size() % TAR_BLOCK_SIZE) % TAR_BLOCK_SIZE;
    return !pad || WriteAll(fd, z.data(), pad, deadline);
}
bool TarFile(int out, int dfd, const File& file, Deadline deadline)
{
    int in = openat(dfd, file.name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0) {
        return false;
    }
    struct stat before {
    }, after{};
    bool ok = fstat(in, &before) == 0 && before.st_nlink == 1 && before.st_uid == getuid() &&
              !(before.st_mode & GROUP_WORLD_WRITE_BITS) && before.st_dev == file.dev && before.st_ino == file.ino &&
              before.st_size == file.size && TarHeader(out, file.name, file.size, deadline);
    Sha256 hash;
    std::array<char, COPY_BUFFER_BYTES> buffer{};
    uint64_t copied = 0;
    while (ok && copied < uint64_t(file.size)) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            ok = false;
            break;
        }
        size_t want = std::min<uint64_t>(buffer.size(), uint64_t(file.size) - copied);
        ssize_t n = read(in, buffer.data(), want);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            ok = false;
            break;
        }
        hash.Add(buffer.data(), size_t(n));
        ok = WriteAll(out, buffer.data(), size_t(n), deadline);
        copied += size_t(n);
    }
    char extra;
    ssize_t extraCount = -1;
    do {
        extraCount = read(in, &extra, 1);
    } while (extraCount < 0 && errno == EINTR);
    ok = ok && extraCount == 0 && fstat(in, &after) == 0 && SameStat(before, after) && hash.Final() == file.sha;
    if (close(in) != 0) {
        ok = false;
    }
    std::array<char, TAR_BLOCK_SIZE> zero{};
    size_t pad = (TAR_BLOCK_SIZE - uint64_t(file.size) % TAR_BLOCK_SIZE) % TAR_BLOCK_SIZE;
    return ok && (!pad || WriteAll(out, zero.data(), pad, deadline));
}
bool RenameNoReplace(int rootfd, const std::string& tmp, const std::string& final)
{
#if defined(SYS_renameat2)
    return syscall(SYS_renameat2, rootfd, tmp.c_str(), rootfd, final.c_str(), 1U) == 0;
#else
    if (linkat(rootfd, tmp.c_str(), rootfd, final.c_str(), 0) != 0) {
        return false;
    }
    if (unlinkat(rootfd, tmp.c_str(), 0) == 0) {
        return true;
    }
    unlinkat(rootfd, final.c_str(), 0);
    return false;
#endif
}
bool PublishTar(int rootfd, int dirfd, const std::string& tmp, const std::string& final, const std::string& manifest,
                const std::vector<File>& files, std::string* sha, uint64_t* size, Deadline deadline)
{
    int fd = openat(rootfd, tmp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    bool ok =
        !Expired(deadline) && fchmod(fd, 0600) == 0 && TarEntry(fd, "device_capture_manifest.json", manifest, deadline);
    for (const auto& f : files) {
        ok = ok && TarFile(fd, dirfd, f, deadline);
    }
    std::array<char, TAR_END_OF_ARCHIVE_BYTES> z{};
    ok = ok && WriteAll(fd, z.data(), z.size(), deadline) && !Expired(deadline) && fdatasync(fd) == 0 &&
         !Expired(deadline);
    struct stat retained {
    }, published{};
    ok = ok && fstat(fd, &retained) == 0 && uint64_t(retained.st_size) <= kMaxArchive;
    if (!ok) {
        unlinkat(rootfd, tmp.c_str(), 0);
        close(fd);
        return false;
    }
    if (!RenameNoReplace(rootfd, tmp, final)) {
        unlinkat(rootfd, tmp.c_str(), 0);
        close(fd);
        return false;
    }
    if (fsync(rootfd) != 0 || fstatat(rootfd, final.c_str(), &published, AT_SYMLINK_NOFOLLOW) != 0 ||
        retained.st_dev != published.st_dev || retained.st_ino != published.st_ino) {
        unlinkat(rootfd, final.c_str(), 0);
        close(fd);
        return false;
    }
    *sha = HashFd(fd, &ok, nullptr, deadline);
    *size = uint64_t(retained.st_size);
    if (close(fd) != 0) {
        ok = false;
    }
    if (!ok) {
        unlinkat(rootfd, final.c_str(), 0);
        sha->clear();
        *size = 0;
    }
    return ok;
}
std::string ReasonsJson(const std::vector<std::string>& r)
{
    std::string s = "[";
    for (size_t i = 0; i < r.size(); ++i) {
        if (i) {
            s += ',';
        }
        s += J(r[i]);
    }
    return s + "]";
}
void Result(bool valid, const std::string& challenge, const std::string& archive, const std::string& sha, uint64_t size,
            pid_t pid, uint64_t ticks, const std::vector<std::string>& reasons)
{
    std::ostringstream o;
    o << "{\"protocol\":\""
      << (g_protocol_v2 ? "mw_perf.ohos_remote_capture.result.v2" : "mw_perf.ohos_remote_capture.result.v1")
      << "\",\"snapshot_valid\":" << (valid ? "true" : "false")
      << ",\"semantic_validation\":false,\"archive_path\":" << J(archive) << ",\"archive_sha256\":" << J(sha)
      << ",\"archive_size\":" << size << ",\"child_pid\":" << pid << ",\"child_start_time_ticks\":" << ticks
      << ",\"request_challenge\":" << J(challenge);
    o << ",\"reasons\":" << ReasonsJson(reasons);
    if (g_protocol_v2) {
        o << ",\"trust_registration\":{\"id\":" << J(g_trust_registration_id)
          << ",\"sha256\":" << J(g_trust_registration_sha) << '}';
    }
    o << '}';
    std::string s = o.str();
    if (s.size() > kMaxResult) {
        s = std::string("{\"protocol\":\"") +
            (g_protocol_v2 ? "mw_perf.ohos_remote_capture.result.v2" : "mw_perf.ohos_remote_capture.result.v1") +
            "\",\"snapshot_valid\":false,\"semantic_validation\":false,\"reasons\":[\"result_too_large\"]}";
    }
    std::cout << s << '\n';
}
} // namespace

int main(int argc, char** argv)
{
    Request r;
    std::string why;
    if (!Parse(argc, argv, &r, &why)) {
        Result(false, r.challenge, "", "", 0, 0, 0, {why});
        return EXIT_SETUP_FAILURE;
    }
    const Deadline deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(r.timeout);
    int rootfd = OpenAbsolute(r.root, O_RDONLY | O_DIRECTORY | O_CLOEXEC, deadline);
    int exefd = OpenAbsolute(r.argv[0], O_RDONLY | O_CLOEXEC, deadline);
    struct stat rootst {
    }, exest{};
    if (rootfd < 0 || fstat(rootfd, &rootst) != 0 || !S_ISDIR(rootst.st_mode) || rootst.st_uid != getuid() ||
        (rootst.st_mode & GROUP_WORLD_ACCESS_BITS)) {
        if (rootfd >= 0) {
            close(rootfd);
        }
        if (exefd >= 0) {
            close(exefd);
        }
        Result(false, r.challenge, "", "", 0, 0, 0, {"invalid_run_root"});
        return EXIT_SETUP_FAILURE;
    }
    if (exefd < 0 || fstat(exefd, &exest) != 0 || !S_ISREG(exest.st_mode) || !(exest.st_mode & ANY_EXECUTE_BITS)) {
        if (exefd >= 0) {
            close(exefd);
        }
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"invalid_sut_executable"});
        return EXIT_SETUP_FAILURE;
    }
    std::string nonce = Nonce();
    std::string dirname = "capture-" + nonce;
    if (nonce.empty() || mkdirat(rootfd, dirname.c_str(), PRIVATE_DIRECTORY_MODE) != 0) {
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"capture_directory_create_failed"});
        return EXIT_SETUP_FAILURE;
    }
    int dirfd = openat(rootfd, dirname.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat dirst {
    }, pathst{};
    if (dirfd < 0 || fstat(dirfd, &dirst) != 0 || fstatat(rootfd, dirname.c_str(), &pathst, AT_SYMLINK_NOFOLLOW) != 0 ||
        dirst.st_dev != pathst.st_dev || dirst.st_ino != pathst.st_ino || dirst.st_uid != getuid() ||
        fchmod(dirfd, PRIVATE_DIRECTORY_MODE) != 0) {
        if (dirfd >= 0) {
            close(dirfd);
        }
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"capture_directory_open_failed"});
        return EXIT_SETUP_FAILURE;
    }
    if (g_protocol_v2) {
        bool declarationsOk = true;
        bool executableDeclared = false;
        for (auto& image : r.images) {
            image.fd = OpenAbsolute(image.path, O_RDONLY | O_CLOEXEC, deadline);
            std::string actual;
            const bool retained =
                image.fd >= 0 && fstat(image.fd, &image.identity) == 0 && S_ISREG(image.identity.st_mode);
            const bool hashed = retained && HashDeclaredImage(image, &actual, deadline);
            declarationsOk = declarationsOk && hashed && actual == image.sha;
            executableDeclared = executableDeclared ||
                                 (image.source == "exe" && image.path == r.argv[0] && SameStat(image.identity, exest));
        }
        if (Expired(deadline) || !declarationsOk || !executableDeclared) {
            close(dirfd);
            close(exefd);
            close(rootfd);
            Result(false, r.challenge, "", "", 0, 0, 0,
                   {Expired(deadline) ? "timeout"
                                      : (declarationsOk ? "runtime_executable_declaration_missing"
                                                        : "prelaunch_image_hash_mismatch")});
            return EXIT_SETUP_FAILURE;
        }
    }
    int flags = fcntl(dirfd, F_GETFD);
    struct sigaction action {};
    action.sa_handler = ForwardSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (flags < 0 || fcntl(dirfd, F_SETFD, flags & ~FD_CLOEXEC) != 0 ||
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0 || sigaction(SIGTERM, &action, nullptr) != 0 ||
        sigaction(SIGINT, &action, nullptr) != 0 || sigaction(SIGHUP, &action, nullptr) != 0) {
        close(dirfd);
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"containment_setup_failed"});
        return EXIT_SETUP_FAILURE;
    }
    std::vector<std::string> envs = r.env;
    auto add = [&envs](const std::string& n, const std::string& v) { envs.push_back(n + "=" + v); };
    add("MW_PERF_RUN_ID", r.run);
    add("MW_PERF_CAPABILITY_ID", r.cap);
    add("MW_PERF_PATH_ID", r.path);
    add("MW_PERF_DEPLOYMENT_MODE", "managed");
    add("MW_PERF_COMM_TRACE_DIR_FD", std::to_string(dirfd));
    add("MW_PERF_TOPOLOGY_GENERATION", r.gen);
    add("MW_PERF_TOPOLOGY_SHA256", r.topo);
    add("IBMW_COMM_TRACE", r.mode);
    add("IBMW_COMM_TRACE_SINK", "managed");
    if (g_protocol_v2) {
        add("MW_PERF_CAPTURE_PROTOCOL", "v2");
        add("MW_PERF_CAPTURE_ROLE", r.role);
        add("MW_PERF_CAPTURE_CAMPAIGN_ID", r.campaign);
        add("MW_PERF_CAPTURE_FAULT", r.fault);
        add("MW_PERF_CAPTURE_CONTRACT_ID", r.contract);
        add("MW_PERF_CAPTURE_CONTRACT_SHA256", r.contract_sha);
        add("MW_PERF_CAPTURE_WORKLOAD_ID", r.workload);
    }
    if (r.exact) {
        add("MW_PERF_EXACT_REQUIRED", "1");
    }
    int pipefd[2];
    int controlfd[2] = {-1, -1};
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nullfd < 0 || pipe2(pipefd, O_CLOEXEC) != 0 ||
        (g_protocol_v2 && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, controlfd) != 0)) {
        if (nullfd >= 0) {
            close(nullfd);
        }
        close(dirfd);
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"status_pipe_failed"});
        return EXIT_SETUP_FAILURE;
    }
    if (g_protocol_v2) {
        const int enabled = 1;
        if (setsockopt(controlfd[0], SOL_SOCKET, SO_PASSCRED, &enabled, sizeof enabled) != 0) {
            close(controlfd[0]);
            close(controlfd[1]);
            close(pipefd[0]);
            close(pipefd[1]);
            close(nullfd);
            close(dirfd);
            close(exefd);
            close(rootfd);
            Result(false, r.challenge, "", "", 0, 0, 0, {"control_socket_credentials_failed"});
            return EXIT_SETUP_FAILURE;
        }
        add("MW_PERF_CAPTURE_CONTROL_FD", std::to_string(controlfd[1]));
    }
    std::vector<char*> av;
    std::vector<char*> ev;
    for (auto& s : r.argv) {
        av.push_back(s.data());
    }
    av.push_back(nullptr);
    for (auto& s : envs) {
        ev.push_back(s.data());
    }
    ev.push_back(nullptr);
    const pid_t expectedParent = getpid();
    pid_t pid = -1;
    if (Expired(deadline)) {
        if (g_protocol_v2) {
            close(controlfd[0]);
            close(controlfd[1]);
        }
        close(pipefd[0]);
        close(pipefd[1]);
        close(nullfd);
        close(dirfd);
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"timeout"});
        return EXIT_SETUP_FAILURE;
    }
#if defined(IBMW_CAPTURE_TEST_HOOKS)
    if (getenv("IBMW_CAPTURE_INJECT_FORK_FAILURE") == nullptr) {
        pid = fork();
    } else {
        errno = EAGAIN;
    }
#else
    pid = fork();
#endif
    if (pid < 0) {
        if (g_protocol_v2) {
            close(controlfd[0]);
            close(controlfd[1]);
        }
        close(pipefd[0]);
        close(pipefd[1]);
        close(nullfd);
        close(dirfd);
        close(exefd);
        close(rootfd);
        Result(false, r.challenge, "", "", 0, 0, 0, {"fork_failed"});
        return EXIT_SETUP_FAILURE;
    }
    if (pid == 0) {
        int e = 0;
        if (g_protocol_v2) {
            for (int fd : {controlfd[1]}) {
                const int inheritedFlags = fcntl(fd, F_GETFD);
                if (inheritedFlags < 0 || fcntl(fd, F_SETFD, inheritedFlags & ~FD_CLOEXEC) != 0) {
                    e = errno ? errno : EIO;
                    WriteAll(pipefd[1], &e, sizeof e);
                    _exit(CHILD_EXIT_SETUP_FAILED);
                }
            }
        }
        if (close(pipefd[0]) != 0 || setpgid(0, 0) != 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 ||
            getppid() != expectedParent || dup2(nullfd, STDIN_FILENO) < 0 || dup2(nullfd, STDOUT_FILENO) < 0 ||
            dup2(nullfd, STDERR_FILENO) < 0 || !CloseOtherFds(dirfd, pipefd[1], exefd, {controlfd[1]})) {
            e = errno ? errno : EIO;
            WriteAll(pipefd[1], &e, sizeof e);
            _exit(CHILD_EXIT_SETUP_FAILED);
        }
        fexecve(exefd, av.data(), ev.data());
        e = errno;
        WriteAll(pipefd[1], &e, sizeof e);
        _exit(CHILD_EXIT_EXEC_FAILED);
    }
    std::vector<std::string> reasons;
    if (close(nullfd) != 0) {
        Reason(&reasons, "close_failed");
    }
    if (close(pipefd[1]) != 0) {
        Reason(&reasons, "close_failed");
    }
    if (g_protocol_v2) {
        close(controlfd[1]);
    }
    if (setpgid(pid, pid) != 0 && errno != EACCES) {
        Reason(&reasons, "setpgid_failed");
    }
    if (close(exefd) != 0) {
        Reason(&reasons, "close_failed");
    }
    uint64_t ticks = 0;
    for (int i = 0; i < START_TICKS_ATTEMPTS && ticks == 0 && !Expired(deadline); ++i) {
        ProcStart(pid, &ticks);
        if (!ticks) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    if (!ticks) {
        Reason(&reasons, "child_start_ticks_unavailable");
    }
    int execerr = 0;
    ssize_t en = -1;
    pollfd execDescriptor{pipefd[0], POLLIN | POLLHUP, 0};
    const int execPolled = PollUntil(&execDescriptor, deadline);
    bool timedout = execPolled == 0;
    if (execPolled > 0) {
        do {
            en = read(pipefd[0], &execerr, sizeof execerr);
        } while (en < 0 && errno == EINTR);
    } else if (execPolled < 0) {
        Reason(&reasons, "exec_status_failed");
    }
    if (close(pipefd[0]) != 0) {
        Reason(&reasons, "close_failed");
    }
    if (timedout) {
        Reason(&reasons, "timeout");
    } else if (en != 0) {
        Reason(&reasons, en == sizeof execerr ? "exec_failed" : "exec_status_failed");
    }
    std::string readyAttestation = "[]";
    std::string completionAttestation = "[]";
    bool readyObserved = false;
    bool completionObserved = false;
    bool completionAttested = false;
    bool evidenceReleased = false;
    bool completionEof = false;
    bool gateReleased = !g_protocol_v2;
    if (g_protocol_v2 && !timedout) {
        pollfd descriptor{controlfd[0], POLLIN | POLLHUP, 0};
        const auto readyDeadline =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(r.ready_timeout));
        const int polled = PollUntil(&descriptor, readyDeadline);
        std::string markerFailure;
        if (polled != 1 || !ReceiveAuthenticatedMarker(controlfd[0], 'R', pid, ticks, &markerFailure)) {
            Reason(&reasons, "handshake_missing");
            if (polled == 0) {
                timedout = true;
                Reason(&reasons, "timeout");
            }
            if (!markerFailure.empty()) {
                Reason(&reasons, "handshake_" + markerFailure);
            }
        } else {
            readyObserved = true;
        }
        if (readyObserved && ValidateRuntimeImages(pid, r, nullptr, deadline, &readyAttestation, &reasons)) {
            const char grant = 'G';
            gateReleased = send(controlfd[0], &grant, 1, MSG_NOSIGNAL) == 1;
            if (!gateReleased) {
                Reason(&reasons, "release_write_failed");
            }
        }

        if (gateReleased) {
            pollfd completionDescriptor{controlfd[0], POLLIN | POLLHUP, 0};
            const auto completionDeadline =
                std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(r.completion_timeout));
            while (std::chrono::steady_clock::now() < completionDeadline && !completionObserved) {
                int completionPolled = PollUntil(&completionDescriptor, completionDeadline);
                if (completionPolled < 0) {
                    Reason(&reasons, "completion_poll_failed");
                    break;
                }
                if (completionPolled == 1) {
                    markerFailure.clear();
                    if (ReceiveAuthenticatedMarker(controlfd[0], 'C', pid, ticks, &markerFailure)) {
                        completionObserved = true;
                    } else {
                        Reason(&reasons, "completion_missing_or_malformed");
                        if (!markerFailure.empty()) {
                            Reason(&reasons, "completion_" + markerFailure);
                        }
                        break;
                    }
                }
            }
            if (!completionObserved) {
                Reason(&reasons, "completion_missing_or_malformed");
                if (Expired(completionDeadline)) {
                    timedout = true;
                    Reason(&reasons, "timeout");
                }
            }
            if (completionObserved && IdentityAlive(pid, ticks)) {
                completionAttested =
                    ValidateRuntimeImages(pid, r, &readyAttestation, deadline, &completionAttestation, &reasons);
            } else if (completionObserved) {
                Reason(&reasons, "completion_not_live");
            }
            if (completionAttested) {
                const char evidence = 'E';
                evidenceReleased = send(controlfd[0], &evidence, 1, MSG_NOSIGNAL) == 1;
                if (!evidenceReleased) {
                    Reason(&reasons, "evidence_release_write_failed");
                }
            }
        }

        if (evidenceReleased) {
            pollfd eofDescriptor{controlfd[0], static_cast<short>(POLLIN | PeerShutdownEvents()), 0};
            const auto eofDeadline =
                std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(r.completion_timeout));
            while (std::chrono::steady_clock::now() < eofDeadline && !completionEof) {
                int eofPolled = PollUntil(&eofDescriptor, eofDeadline);
                if (eofPolled < 0) {
                    Reason(&reasons, "completion_poll_failed");
                    break;
                }
                if (eofPolled == 1) {
                    if (ReceiveDrainedSeqpacketClosure(controlfd[0], eofDescriptor.revents)) {
                        completionEof = true;
                    } else {
                        Reason(&reasons, "completion_missing_or_malformed");
                        break;
                    }
                }
            }
            if (!completionEof) {
                Reason(&reasons, "completion_missing_or_malformed");
                if (Expired(eofDeadline)) {
                    timedout = true;
                    Reason(&reasons, "timeout");
                }
            }
        }
        if (close(controlfd[0]) != 0) {
            Reason(&reasons, "close_failed");
        }
    }
    int status = 0;
    bool reaped = false;
    bool desc = false;
    bool adoptedReaped = false;
    std::map<pid_t, uint64_t> known;
    if (ticks) {
        known[pid] = ticks;
    }
    while (!reaped) {
        if (DiscoverDescendants(pid, &known)) {
            desc = true;
            SignalLeaderGroup(pid, ticks, SIGTERM, &reasons);
            SignalIdentities(known, SIGTERM, pid, &reasons);
        }
        ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
        desc = desc || adoptedReaped || known.size() > 1;
        if (reaped) {
            break;
        }
        if (g_forwarded_signal != 0) {
            const int forwarded = static_cast<int>(g_forwarded_signal);
            g_forwarded_signal = 0;
            SignalLeaderGroup(pid, ticks, forwarded, &reasons);
            SignalIdentities(known, forwarded, pid, &reasons);
        }
        if (timedout || Expired(deadline)) {
            timedout = true;
            Reason(&reasons, "timeout");
            SignalLeaderGroup(pid, ticks, SIGTERM, &reasons);
            SignalIdentities(known, SIGTERM, pid, &reasons);
            auto grace = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
            while (std::chrono::steady_clock::now() < grace) {
                if (DiscoverDescendants(pid, &known)) {
                    desc = true;
                }
                SignalIdentities(known, SIGTERM, pid, &reasons);
                ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
                desc = desc || adoptedReaped || known.size() > 1;
                if (reaped) {
                    break;
                }
                std::this_thread::sleep_for(REAP_POLL_INTERVAL);
            }
            if (!reaped) {
                Reason(&reasons, "sigkill_escalation");
                SignalLeaderGroup(pid, ticks, SIGKILL, &reasons);
                SignalIdentities(known, SIGKILL, pid, &reasons);
                auto killDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                while (std::chrono::steady_clock::now() < killDeadline && !reaped) {
                    DiscoverDescendants(pid, &known);
                    SignalIdentities(known, SIGKILL, pid, &reasons);
                    ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
                    if (!reaped) {
                        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
                    }
                }
                if (!reaped) {
                    Reason(&reasons, "reap_deadline_exceeded");
                }
            }
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    DiscoverDescendants(pid, &known);
    SignalIdentities(known, SIGTERM, pid, &reasons);
    auto adoptedGrace = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < adoptedGrace) {
        if (DiscoverDescendants(pid, &known)) {
            desc = true;
        }
        SignalIdentities(known, SIGTERM, pid, &reasons);
        ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
        desc = desc || adoptedReaped || known.size() > 1;
        if (std::none_of(known.begin(), known.end(),
                         [](const auto& item) { return IdentityAlive(item.first, item.second); })) {
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    SignalIdentities(known, SIGKILL, pid, &reasons);
    auto adoptedKill = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < adoptedKill) {
        DiscoverDescendants(pid, &known);
        SignalIdentities(known, SIGKILL, pid, &reasons);
        ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
        if (std::none_of(known.begin(), known.end(),
                         [](const auto& item) { return IdentityAlive(item.first, item.second); })) {
            break;
        }
        std::this_thread::sleep_for(REAP_POLL_INTERVAL);
    }
    DiscoverDescendants(pid, &known);
    ReapNonblocking(pid, &status, &reaped, &adoptedReaped, &reasons);
    bool identitySurvived = false;
    for (const auto& [recordedPid, recordedStart] : known) {
        if (IdentityAlive(recordedPid, recordedStart)) {
            identitySurvived = true;
            Reason(&reasons, recordedPid == pid ? "leader_identity_survived" : "descendant_identity_survived");
        }
    }
    if (identitySurvived) {
        if (close(dirfd) != 0 || close(rootfd) != 0) {
            Reason(&reasons, "close_failed");
        }
        Result(false, r.challenge, "", "", 0, pid, ticks, reasons);
        return 1;
    }
    if (desc) {
        Reason(&reasons, "descendant_detected");
    }
    if (!reaped || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        Reason(&reasons, "child_not_zero_exit");
    }
    const bool completionOk =
        !g_protocol_v2 || (completionObserved && completionAttested && evidenceReleased && completionEof);
    std::string boot = BootId();
    if (boot.empty()) {
        Reason(&reasons, "boot_id_unavailable");
    }
    std::string completionDocument;
    std::string attestationDocument;
    if (g_protocol_v2) {
        std::ostringstream completionJson;
        std::ostringstream attestationJson;
        completionJson << "{\"boot_id\":" << J(boot) << ",\"campaign_id\":" << J(r.campaign)
                       << ",\"capture_role\":" << J(r.role) << ",\"child_pid\":" << pid
                       << ",\"child_start_time_ticks\":" << ticks << ",\"complete\":true,\"completion_attested\":true"
                       << ",\"completion_images_sha256\":" << J(Hash(completionAttestation))
                       << ",\"completion_images\":" << completionAttestation
                       << ",\"completion_eof_observed\":true,\"evidence_released\":true"
                       << ",\"protocol\":\"mw_perf.ohos_device_completion.v2\""
                       << ",\"ready\":true,\"ready_attested\":true,\"ready_images_sha256\":"
                       << J(Hash(readyAttestation)) << ",\"released\":true,\"request_challenge\":" << J(r.challenge)
                       << ",\"run_id\":" << J(r.run) << '}';
        attestationJson << "{\"boot_id\":" << J(boot) << ",\"campaign_id\":" << J(r.campaign)
                        << ",\"capture_role\":" << J(r.role) << ",\"child_pid\":" << pid
                        << ",\"child_start_time_ticks\":" << ticks << ",\"completion_attested\":true"
                        << ",\"completion_images\":" << completionAttestation
                        << ",\"completion_images_sha256\":" << J(Hash(completionAttestation))
                        << ",\"completion_eof_observed\":true,\"evidence_released\":true,\"live_images\":"
                        << readyAttestation << ",\"prelaunch_images\":" << RuntimeImagesJson(r.images)
                        << ",\"protocol\":\"mw_perf.ohos_runtime_attestation.v2\",\"ready_attested\":true"
                        << ",\"ready_images_sha256\":" << J(Hash(readyAttestation))
                        << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run) << '}';
        completionDocument = completionJson.str();
        attestationDocument = attestationJson.str();
        if (!completionOk || !gateReleased ||
            !WriteCaptureFile(dirfd, "device_completion.json", completionDocument, deadline) ||
            !WriteCaptureFile(dirfd, "device_runtime_attestation.json", attestationDocument, deadline)) {
            if (Expired(deadline)) {
                Reason(&reasons, "timeout");
            }
            Reason(&reasons, "device_attestation_write_failed");
        }
        for (auto& image : r.images) {
            if (image.fd >= 0 && close(image.fd) != 0) {
                Reason(&reasons, "close_failed");
            }
            image.fd = -1;
        }
    }
    auto first = Scan(dirfd, &reasons, deadline);
    if (!Expired(deadline)) {
        std::this_thread::sleep_for(std::min(SCAN_SETTLE_DELAY, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                    deadline - std::chrono::steady_clock::now())));
    }
    auto second = Scan(dirfd, &reasons, deadline);
    if (!SameScans(first, second)) {
        Reason(&reasons, "entries_changed_between_scans");
    }
    std::string tree = TreeHash(second);
    std::string selfsha;
    int self = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    bool hashok = false;
    if (self >= 0) {
        selfsha = HashFd(self, &hashok, nullptr, deadline);
    }
    if (self < 0 || !hashok || close(self) != 0) {
        Reason(&reasons, "agent_hash_failed");
    }
    bool valid = reasons.empty();
    std::ostringstream m;
    const std::string requestSha = Hash(CanonicalRequest(r));
    m << "{\"protocol\":\"" << (g_protocol_v2 ? "mw_perf.ohos_remote_capture.v2" : "mw_perf.ohos_remote_capture.v1")
      << "\",\"nonce\":" << J(nonce) << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run)
      << ",\"capability_id\":" << J(r.cap) << ",\"path_id\":" << J(r.path) << ",\"topology_generation\":" << J(r.gen)
      << ",\"topology_sha256\":" << J(r.topo) << ",\"trace_mode\":" << J(r.mode)
      << ",\"exact_required\":" << (r.exact ? "true" : "false") << ",\"boot_id\":" << J(boot)
      << ",\"agent_executable_sha256\":" << J(selfsha) << ",\"request_sha256\":" << J(requestSha)
      << ",\"child_pid\":" << pid << ",\"child_start_time_ticks\":" << ticks << ",\"wait_status\":" << status
      << ",\"graceful\":" << ((reaped && WIFEXITED(status) && !timedout) ? "true" : "false") << ",\"no_escalation\":"
      << (std::find(reasons.begin(), reasons.end(), "sigkill_escalation") == reasons.end() ? "true" : "false")
      << ",\"descendant_policy\":\"forbid\",\"descendant_detected\":" << (desc ? "true" : "false")
      << ",\"semantic_validation\":false";
    if (g_protocol_v2) {
        m << ",\"campaign_id\":" << J(r.campaign) << ",\"capture_role\":" << J(r.role) << ",\"fault\":" << J(r.fault)
          << ",\"workload_id\":" << J(r.workload) << ",\"registration_contract\":{\"id\":" << J(r.contract)
          << ",\"sha256\":" << J(r.contract_sha) << "},\"trust_registration\":{\"id\":" << J(r.trust_registration)
          << ",\"sha256\":" << J(r.trust_registration_sha) << "},\"runtime_images\":" << RuntimeImagesJson(r.images)
          << ",\"completion_attested\":" << (completionAttested ? "true" : "false")
          << ",\"completion_eof_observed\":" << (completionEof ? "true" : "false")
          << ",\"completion_images\":" << completionAttestation
          << ",\"completion_images_sha256\":" << J(Hash(completionAttestation))
          << ",\"evidence_released\":" << (evidenceReleased ? "true" : "false")
          << ",\"ready_images_sha256\":" << J(Hash(readyAttestation))
          << ",\"ready_attested\":" << (readyObserved && gateReleased ? "true" : "false")
          << ",\"ready_observed\":" << (readyObserved ? "true" : "false")
          << ",\"release_granted\":" << (gateReleased ? "true" : "false")
          << ",\"completion_observed\":" << (completionOk ? "true" : "false")
          << ",\"device_completion_sha256\":" << J(Hash(completionDocument))
          << ",\"device_runtime_attestation_sha256\":" << J(Hash(attestationDocument));
    }
    m << ",\"source_files\":[";
    for (size_t i = 0; i < second.size(); ++i) {
        if (i) {
            m << ',';
        }
        m << "{\"name\":" << J(second[i].name) << ",\"size\":" << second[i].size << ",\"sha256\":" << J(second[i].sha)
          << '}';
    }
    m << "],\"archive_tree_sha256\":" << J(tree) << ",\"snapshot_valid\":" << (valid ? "true" : "false")
      << ",\"reasons\":" << ReasonsJson(reasons) << '}';
    std::string final = "capture-" + r.challenge + ".tar";
    std::string tmp = "." + final + ".tmp-" + nonce;
    std::string archiveSha;
    uint64_t archiveSize = 0;
    if (valid && !PublishTar(rootfd, dirfd, tmp, final, m.str(), second, &archiveSha, &archiveSize, deadline)) {
        if (Expired(deadline)) {
            Reason(&reasons, "timeout");
        }
        Reason(&reasons, "archive_publish_failed");
        valid = false;
    }
    if (close(dirfd) != 0 || close(rootfd) != 0) {
        Reason(&reasons, "close_failed");
        valid = false;
    }
    Result(valid, r.challenge, valid ? r.root + "/" + final : "", valid ? archiveSha : "", valid ? archiveSize : 0, pid,
           ticks, reasons);
    return valid ? 0 : 1;
}
