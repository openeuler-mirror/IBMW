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

// JSON bulk messages: a JSON-described header followed by a binary region,
// carried in one zero-copy loan (docs/json_message_spec.md).
// Small messages are JSON-encoded whole ("json:<type>", json_transport.h).
// Messages with a large binary part (point clouds, scans, maps, images) keep
// their metadata in a JSON type H and the bulk bytes next to it:
//   JsonBulkFrame (64 bytes) | header JSON | pad | payload (64-byte aligned)
// The frame travels on the loan fast lane under the message type
// "jsonbin:<H::kTypeName>", so it needs a transport with loaned POD topics
// (the shm transport); there is no silent copy fallback, as for
// LoanedSubscriber. The receiver checks the frame magic, its version and the
// hash of H's JSON schema, so a peer built with another definition of H is
// rejected rather than misread.
// Typical use
// -----------
//   // Setup (Init state):
//   publisher_.emplace(core_.GetTransport().GetPublisher("/ibmw/cloud"));
//   publisher_->Register(1 << 20);
//   // Hot path:
//   auto loan = publisher_->Borrow(points * point_step);
//   if (loan) {
//     FillPoints(loan.payload());                  // direct write into shm
//     publisher_->Publish(std::move(loan), header);
//   }
//   ibmw::json::JsonBulkSubscriber<Cloud>::Attach(
//       core_.GetTransport().GetSubscriber("/ibmw/cloud"),
//       [](const Cloud& header, std::span<const std::byte> payload) {
//         // payload points into the shm chunk until the callback returns.
//       });

#pragma once

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <nlohmann/json.hpp>

#include "cpp/transport/loaned_sample.h"
#include "cpp/transport/loaned_subscriber.h"
#include "cpp/transport/transport_handle.h"
#include "cpp/util/json_serialization.h"

namespace ibmw::json {

// A JSON type usable as bulk header: a JsonMessage whose JSON schema is known
// at compile time (generated types carry kJsonSchema).
template <typename T>
concept JsonBulkHeader = JsonMessage<T> && requires {
    { T::kJsonSchema } -> std::convertible_to<const char*>;
};

inline constexpr uint32_t kJsonBulkMagic = 0x424A4249; // "IBJB" little-endian
inline constexpr uint16_t kJsonBulkVersion = 1;
inline constexpr size_t kJsonBulkPayloadAlignment = 64;
inline constexpr size_t kJsonBulkDefaultHeaderReserve = 4096;

// FNV-1a 64 of a NUL-terminated string, usable in constant expressions.
constexpr uint64_t JsonBulkHash(const char* text) noexcept
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (; *text != '\0'; ++text) {
        hash ^= static_cast<uint8_t>(*text);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

// Identity of a header type: its name and its schema.
template <JsonBulkHeader H>
constexpr uint64_t JsonBulkSchemaHash() noexcept
{
    return JsonBulkHash(H::kJsonSchema) ^ (JsonBulkHash(H::kTypeName) * 0x9E3779B97F4A7C15ULL);
}

template <JsonBulkHeader H>
const std::string& JsonBulkMsgType()
{
    static const std::string name = std::string("jsonbin:") + H::kTypeName;
    return name;
}

// Fixed frame header at offset 0 of the loaned region. Little-endian, as
// every target (x86_64, aarch64) is.
struct JsonBulkFrame {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;          // reserved, 0
    uint32_t header_offset;  // == sizeof(JsonBulkFrame)
    uint32_t header_len;     // bytes of header JSON, no terminator
    uint64_t payload_offset; // multiple of kJsonBulkPayloadAlignment
    uint64_t payload_len;
    uint64_t schema_hash;
    uint8_t reserved[24];
};
static_assert(sizeof(JsonBulkFrame) == 64, "JsonBulkFrame layout is part of the wire format");
static_assert(std::is_trivially_copyable_v<JsonBulkFrame>);

enum class JsonBulkStatus : uint8_t {
    kOk,
    kTooSmall, // region smaller than a frame
    kBadMagic,
    kBadVersion,
    kSchemaMismatch, // other header type or other definition of it
    kBadLayout,      // offsets or lengths outside the region
    kBadHeader,      // header JSON does not parse into H
};

inline const char* JsonBulkStatusName(JsonBulkStatus status) noexcept
{
    switch (status) {
        case JsonBulkStatus::kOk:
            return "ok";
        case JsonBulkStatus::kTooSmall:
            return "too small";
        case JsonBulkStatus::kBadMagic:
            return "bad magic";
        case JsonBulkStatus::kBadVersion:
            return "bad version";
        case JsonBulkStatus::kSchemaMismatch:
            return "schema mismatch";
        case JsonBulkStatus::kBadLayout:
            return "bad layout";
        case JsonBulkStatus::kBadHeader:
            return "bad header";
    }
    return "unknown";
}

constexpr size_t JsonBulkPayloadOffset(size_t headerReserve) noexcept
{
    const size_t end = sizeof(JsonBulkFrame) + headerReserve;
    return (end + kJsonBulkPayloadAlignment - 1) / kJsonBulkPayloadAlignment * kJsonBulkPayloadAlignment;
}

// Bytes of a frame with `headerReserve` bytes for the header JSON.
constexpr size_t JsonBulkFrameSize(size_t headerReserve, size_t payloadBytes) noexcept
{
    return JsonBulkPayloadOffset(headerReserve) + payloadBytes;
}

// Writes the frame header and header JSON into a region laid out by
// JsonBulkFrameSize(header_reserve, payload_len); the payload is already in
// place. False (region untouched) if the header JSON exceeds the reserve.
template <JsonBulkHeader H>
bool EncodeJsonBulkFrame(void* region, size_t regionSize, size_t headerReserve, const H& header, size_t payloadLen)
{
    const size_t payloadOffset = JsonBulkPayloadOffset(headerReserve);
    if (region == nullptr || regionSize < payloadOffset || regionSize - payloadOffset < payloadLen) {
        return false;
    }
    nlohmann::json j = header;
    const std::string text = j.dump();
    if (text.size() > headerReserve) {
        return false;
    }
    auto* bytes = static_cast<std::byte*>(region);
    std::copy_n(reinterpret_cast<const std::byte*>(text.data()), text.size(), bytes + sizeof(JsonBulkFrame));
    JsonBulkFrame frame{};
    frame.magic = kJsonBulkMagic;
    frame.version = kJsonBulkVersion;
    frame.header_offset = sizeof(JsonBulkFrame);
    frame.header_len = static_cast<uint32_t>(text.size());
    frame.payload_offset = payloadOffset;
    frame.payload_len = payloadLen;
    frame.schema_hash = JsonBulkSchemaHash<H>();
    std::copy_n(reinterpret_cast<const std::byte*>(&frame), sizeof(frame), bytes);
    return true;
}

// Validates a received region and parses its header; `payload` then views the
// binary part inside the region.
template <JsonBulkHeader H>
JsonBulkStatus DecodeJsonBulkFrame(const void* region, size_t regionSize, H& header,
                                   std::span<const std::byte>& payload) noexcept
{
    if (region == nullptr || regionSize < sizeof(JsonBulkFrame)) {
        return JsonBulkStatus::kTooSmall;
    }
    JsonBulkFrame frame;
    std::copy_n(static_cast<const std::byte*>(region), sizeof(frame), reinterpret_cast<std::byte*>(&frame));
    if (frame.magic != kJsonBulkMagic) {
        return JsonBulkStatus::kBadMagic;
    }
    if (frame.version != kJsonBulkVersion) {
        return JsonBulkStatus::kBadVersion;
    }
    if (frame.schema_hash != JsonBulkSchemaHash<H>()) {
        return JsonBulkStatus::kSchemaMismatch;
    }
    if (frame.header_offset != sizeof(JsonBulkFrame) || frame.header_len > regionSize - frame.header_offset ||
        frame.payload_offset % kJsonBulkPayloadAlignment != 0 ||
        frame.payload_offset < uint64_t{frame.header_offset} + frame.header_len || frame.payload_offset > regionSize ||
        frame.payload_len > regionSize - frame.payload_offset) {
        return JsonBulkStatus::kBadLayout;
    }
    const auto* bytes = static_cast<const std::byte*>(region);
    try {
        const auto* text = reinterpret_cast<const char*>(bytes + frame.header_offset);
        nlohmann::json::parse(text, text + frame.header_len).get_to(header);
    } catch (...) {
        return JsonBulkStatus::kBadHeader;
    }
    payload = std::span<const std::byte>(bytes + frame.payload_offset, static_cast<size_t>(frame.payload_len));
    return JsonBulkStatus::kOk;
}

// Receive counters of one subscription; readable from any thread.
struct JsonBulkStats {
    std::atomic<uint64_t> delivered{0};
    std::atomic<uint64_t> rejected{0};
    std::atomic<uint64_t> schema_mismatch{0};
};

// A borrowed frame: write the payload, then hand it to
// JsonBulkPublisher::Publish(). Releasing it unpublished returns the chunk.
class JsonBulkLoan {
public:
    JsonBulkLoan() = default;
    explicit operator bool() const noexcept { return sample_.is_valid(); }
    std::span<std::byte> payload() noexcept
    {
        if (!sample_.is_valid()) {
            return {};
        }
        return {reinterpret_cast<std::byte*>(sample_.get()) + JsonBulkPayloadOffset(header_reserve_), payload_len_};
    }
    // Region address, for zero-copy checks.
    const void* region() const noexcept { return sample_.get(); }

private:
    template <JsonBulkHeader>
    friend class JsonBulkPublisher;
    JsonBulkLoan(ibmw::transport::LoanedSample<JsonBulkFrame>&& sample, size_t headerReserve, size_t payloadLen)
        : sample_(std::move(sample)), header_reserve_(headerReserve), payload_len_(payloadLen)
    {}

    ibmw::transport::LoanedSample<JsonBulkFrame> sample_;
    size_t header_reserve_ = 0;
    size_t payload_len_ = 0;
};

template <JsonBulkHeader H>
class JsonBulkPublisher {
public:
    explicit JsonBulkPublisher(ibmw::transport::SenderRef sender, size_t headerReserve = kJsonBulkDefaultHeaderReserve)
        : sender_(sender), header_reserve_(headerReserve)
    {}

    // Registers the loan topic; Init state only. `initialSizeHint` is the
    // typical payload size, larger loans are still served.
    bool Register(size_t initialSizeHint)
    {
        return sender_.RegisterLoanedPodTopic(JsonBulkMsgType<H>(), JsonBulkFrameSize(header_reserve_, initialSizeHint),
                                              kJsonBulkPayloadAlignment);
    }

    // Empty loan if the transport cannot lend that much.
    JsonBulkLoan Borrow(size_t payloadBytes)
    {
        auto sample = ibmw::transport::LoanedSample<JsonBulkFrame>::BorrowBytes(
            sender_, JsonBulkMsgType<H>(), JsonBulkFrameSize(header_reserve_, payloadBytes));
        if (!sample.is_valid()) {
            return {};
        }
        return JsonBulkLoan(std::move(sample), header_reserve_, payloadBytes);
    }

    // Writes the header and hands the frame to the transport. False, and the
    // chunk is released, if the loan is empty or the header JSON exceeds the
    // reserve. True means handed over: the loan API does not report whether
    // the transport then delivered it.
    bool Publish(JsonBulkLoan&& loan, const H& header)
    {
        if (!loan) {
            return false;
        }
        if (!EncodeJsonBulkFrame(loan.sample_.get(), loan.sample_.size_bytes(), loan.header_reserve_, header,
                                 loan.payload_len_)) {
            loan.sample_.Release();
            return false;
        }
        return ibmw::transport::LoanedSample<JsonBulkFrame>::Publish(sender_, std::move(loan.sample_));
    }

    // Convenience for data that already sits in a buffer: one copy into shm.
    bool Publish(const H& header, std::span<const std::byte> payload)
    {
        auto loan = Borrow(payload.size());
        if (!loan) {
            return false;
        }
        if (!payload.empty()) {
            std::copy_n(payload.data(), payload.size(), loan.payload().data());
        }
        return Publish(std::move(loan), header);
    }

private:
    ibmw::transport::SenderRef sender_;
    size_t header_reserve_;
};

template <JsonBulkHeader H>
class JsonBulkSubscriber {
public:
    // `payload` points into the shm chunk and dies when the callback returns.
    using Callback = std::function<void(const H& header, std::span<const std::byte> payload)>;

    // Attaches in Init state. Invalid frames are dropped and counted in `stats`
    // (optional); false if no transport serves loans for the topic.
    static bool Attach(ibmw::transport::ReceiverRef receiver, Callback callback,
                       std::shared_ptr<JsonBulkStats> stats = nullptr) noexcept
    {
        try {
            if (!receiver || !callback) {
                return false;
            }
            if (!stats) {
                stats = std::make_shared<JsonBulkStats>();
            }
            return ibmw::transport::LoanedSubscriber<JsonBulkFrame>::AttachBytes(
                receiver, JsonBulkMsgType<H>(),
                [callback = std::move(callback), stats](const JsonBulkFrame& frame, size_t size) {
                    H header;
                    std::span<const std::byte> payload;
                    const auto status = DecodeJsonBulkFrame(&frame, size, header, payload);
                    if (status != JsonBulkStatus::kOk) {
                        stats->rejected.fetch_add(1, std::memory_order_relaxed);
                        if (status == JsonBulkStatus::kSchemaMismatch) {
                            stats->schema_mismatch.fetch_add(1, std::memory_order_relaxed);
                        }
                        return;
                    }
                    stats->delivered.fetch_add(1, std::memory_order_relaxed);
                    callback(header, payload);
                });
        } catch (...) {
            return false;
        }
    }
};

} // namespace ibmw::json
