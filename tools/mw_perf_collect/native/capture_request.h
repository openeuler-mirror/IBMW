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

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <vector>

// Request parsing, hashing and JSON helpers shared by the OHOS capture agent.
namespace mw_perf_capture {
inline constexpr unsigned WORD_BITS = 32;
inline constexpr int BITS_PER_BYTE = 8;
inline constexpr int BYTES_PER_WORD = 4;
inline constexpr size_t SHA256_BLOCK_BYTES = 64;
inline constexpr int SHA256_MESSAGE_WORDS = 16;
inline constexpr int SHA256_ROUNDS = 64;
inline constexpr int SHA256_SCHEDULE_LAG = 7;
inline constexpr int SHA256_STATE_WORDS = 8;
inline constexpr size_t SHA256_LENGTH_OFFSET = 56;
inline constexpr int SHA256_LENGTH_BYTES = 8;
inline constexpr int HEX_CHARS_PER_WORD = 8;
inline constexpr size_t SHA256_DIGEST_HEX_CHARS = 64;
inline constexpr unsigned HEX_BASE = 16;
inline constexpr uint32_t SHA256_ROUND_CONSTANTS[SHA256_ROUNDS] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
using Deadline = std::chrono::steady_clock::time_point;

// Set by Parse: whether the request uses protocol v2 and its trust registration.
extern bool g_protocol_v2;
extern std::string g_trust_registration_id;
extern std::string g_trust_registration_sha;

// Writes the lowest `digits` digits of v in `base` (at most 16), zero padded; returns the end of the digits.
char* WriteDigits(char* out, uint64_t v, size_t digits, unsigned base);
bool Expired(Deadline deadline);

struct Sha256 {
    uint32_t h[8]{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint64_t bits = 0;
    std::array<unsigned char, SHA256_BLOCK_BYTES> buf{};
    size_t used = 0;
    static uint32_t R(uint32_t x, unsigned n) { return (x >> n) | (x << (WORD_BITS - n)); }
    // Expands one 64-byte block into the 64-word message schedule.
    static void Schedule(const unsigned char* p, uint32_t* w)
    {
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
    }
    void Block(const unsigned char* p)
    {
        uint32_t w[SHA256_ROUNDS];
        Schedule(p, w);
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
            uint32_t t1 = q + s1 + ch + SHA256_ROUND_CONSTANTS[i] + w[i];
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

std::string Hash(const std::string& s);
bool WriteAll(int fd, const void* data, size_t n, Deadline deadline = Deadline::max());
std::string HashFd(int fd, bool* ok, std::string* bytes = nullptr, Deadline deadline = Deadline::max());
std::string J(std::string_view s);
bool ParseU64(const std::string& s, uint64_t* out);
void Reason(std::vector<std::string>* r, const std::string& s);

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
std::string RuntimeImagesJson(const std::vector<RuntimeImage>& images);
bool Parse(int argc, char** argv, Request* r, std::string* why);
std::string CanonicalRequest(const Request& r);

} // namespace mw_perf_capture
