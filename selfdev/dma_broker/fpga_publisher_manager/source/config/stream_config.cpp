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

#include "dma_data_manager/stream_config.h"
#include <stdexcept>
#include <toml++/toml.hpp>
#include <unordered_set>

namespace dma_data_manager {
namespace {
std::string ReadIdentifier(const toml::table& table, const char* key)
{
    const auto value = table[key].value<std::string>();
    if (!value || value->empty() || value->find_first_of(" \t\r\n") != std::string::npos) {
        throw std::runtime_error(std::string("invalid or missing identifier: ") + key);
    }
    return *value;
}
uint32_t ReadNumber(const toml::table& table, const char* key, uint32_t fallback, bool required = false)
{
    if (!table.contains(key) && !required) {
        return fallback;
    }
    const auto value = table[key].value<int64_t>();
    if (!table[key].is_integer() || !value || *value < 0 || uint64_t(*value) > UINT32_MAX) {
        throw std::runtime_error(std::string("invalid or missing unsigned integer: ") + key);
    }
    return static_cast<uint32_t>(*value);
}
void ValidateStreamFields(const toml::table& table)
{
    const std::unordered_set<std::string> fields{
        "name",          "device",          "queue_id",          "topic",
        "packet_stride", "ring_size_index", "buffer_size_index", "completion_ring_size_index",
        "frame_mode",    "packet_count",    "packet_groups",     "payload_layout",
        "width",         "height",          "valid_height",      "pad_top",
        "block_rows",    "status_offset"};
    for (const auto& [key, value] : table) {
        if (!fields.count(std::string(key.str()))) {
            throw std::runtime_error("unknown stream field: " + std::string(key.str()));
        }
    }
}

StreamConfig ReadStreamParameters(const toml::table& table)
{
    StreamConfig stream;
    stream.name = ReadIdentifier(table, "name");
    stream.device = ReadIdentifier(table, "device");
    stream.topic = ReadIdentifier(table, "topic");
    stream.frameMode = ReadIdentifier(table, "frame_mode");
    if (table.contains("payload_layout")) {
        stream.payloadLayout = ReadIdentifier(table, "payload_layout");
    }
    stream.queueId = ReadNumber(table, "queue_id", UINT32_MAX, true);
    stream.packetStride = ReadNumber(table, "packet_stride", stream.packetStride);
    stream.ringSizeIndex = ReadNumber(table, "ring_size_index", stream.ringSizeIndex);
    stream.bufferSizeIndex = ReadNumber(table, "buffer_size_index", stream.bufferSizeIndex);
    stream.completionRingSizeIndex = ReadNumber(table, "completion_ring_size_index", stream.completionRingSizeIndex);
    stream.packetCount = ReadNumber(table, "packet_count", 0, true);
    if (stream.device.front() != '/' || stream.queueId > 4 || stream.packetStride < 4096 ||
        stream.packetStride > 65536 || (stream.packetStride & (stream.packetStride - 1)) || stream.ringSizeIndex > 15 ||
        stream.bufferSizeIndex > 15 || stream.completionRingSizeIndex > 15 || !stream.packetCount ||
        stream.packetCount > 64 ||
        (stream.frameMode != "completion" && stream.frameMode != "irq_notify" &&
         stream.frameMode != "irq_notify_latest")) {
        throw std::runtime_error("invalid queue, stride, size index, packet count or frame mode");
    }
    if (stream.frameMode == "irq_notify" && stream.queueId >= 3) {
        throw std::runtime_error("irq_notify requires an image User IRQ on Q0-Q2");
    }
    return stream;
}

void ReadPacketGroups(const toml::table& table, StreamConfig& stream)
{
    const auto* groups = table["packet_groups"].as_array();
    if (!groups || groups->empty()) {
        throw std::runtime_error("packet_groups must be a nonempty array");
    }
    for (const auto& entry : *groups) {
        const auto* group = entry.as_table();
        if (!group || group->size() != 2 || !group->contains("count") || !group->contains("length")) {
            throw std::runtime_error("packet group requires only count and length");
        }
        const auto count = ReadNumber(*group, "count", 0, true);
        const auto length = ReadNumber(*group, "length", 0, true);
        if (!count || count > stream.packetCount - stream.packetLengths.size() || !length ||
            length > stream.packetStride || length > UINT16_MAX) {
            throw std::runtime_error("invalid packet group count or length");
        }
        stream.packetLengths.insert(stream.packetLengths.end(), count, length);
    }
    if (stream.packetLengths.size() != stream.packetCount) {
        throw std::runtime_error("packet_groups count must equal packet_count");
    }
}

uint64_t ReadNchwGeometry(const toml::table& table, StreamConfig& stream)
{
    stream.width = ReadNumber(table, "width", 0, true);
    stream.height = ReadNumber(table, "height", 0, true);
    stream.validHeight = ReadNumber(table, "valid_height", 0, true);
    stream.padTop = ReadNumber(table, "pad_top", 0, true);
    stream.statusOffset = ReadNumber(table, "status_offset", 0, true);
    if (stream.width > 4096 || stream.height > 65536) {
        throw std::runtime_error("NCHW geometry exceeds supported bounds");
    }
    const uint64_t plane = uint64_t(stream.width) * stream.height * 4;
    if (!stream.width || stream.width % 32 || !stream.height || !stream.validHeight ||
        uint64_t(stream.padTop) + stream.validHeight > stream.height || plane * 3 > stream.statusOffset ||
        stream.statusOffset % stream.packetStride) {
        throw std::runtime_error("invalid NCHW geometry or status offset");
    }
    return plane;
}

void BuildNchwPacketOffsets(const toml::table& table, StreamConfig& stream, uint64_t plane)
{
    const auto* blocks = table["block_rows"].as_array();
    if (!blocks || blocks->empty() || blocks->size() * 3 + 1 != stream.packetCount) {
        throw std::runtime_error("NCHW needs three channel packets per block plus status");
    }
    uint64_t row = 0;
    for (const auto& value : *blocks) {
        const auto rows = value.value<int64_t>();
        if (!value.is_integer() || !rows || *rows <= 0 || uint64_t(*rows) > stream.validHeight - row) {
            throw std::runtime_error("invalid NCHW block_rows");
        }
        for (uint32_t ch = 0; ch < 3; ++ch) {
            const uint64_t offset = ch * plane + (stream.padTop + row) * stream.width * 4;
            if (offset > UINT32_MAX ||
                uint64_t(*rows) * stream.width * 4 != stream.packetLengths[stream.packetOffsets.size()]) {
                throw std::runtime_error("NCHW block length mismatch");
            }
            stream.packetOffsets.push_back(static_cast<uint32_t>(offset));
        }
        stream.blockRows.push_back(static_cast<uint32_t>(*rows));
        row += static_cast<uint64_t>(*rows);
    }
    if (row != stream.validHeight || (stream.packetLengths.back() != 64 && stream.packetLengths.back() != 96)) {
        throw std::runtime_error("NCHW valid rows or status length mismatch");
    }
    stream.packetOffsets.push_back(stream.statusOffset);
}

void ReadPayloadLayout(const toml::table& table, StreamConfig& stream)
{
    if (stream.payloadLayout == "nchw_fp32") {
        const auto plane = ReadNchwGeometry(table, stream);
        BuildNchwPacketOffsets(table, stream, plane);
        return;
    }
    if (stream.payloadLayout == "packet_slots") {
        for (const auto* key : {"width", "height", "valid_height", "pad_top", "block_rows", "status_offset"}) {
            if (table.contains(key)) {
                throw std::runtime_error("NCHW fields require nchw_fp32 layout");
            }
        }
        return;
    }
    throw std::runtime_error("unknown payload_layout");
}

StreamConfig ReadStream(const toml::node& item)
{
    const auto* table = item.as_table();
    if (!table) {
        throw std::runtime_error("stream must be a table");
    }
    ValidateStreamFields(*table);
    auto stream = ReadStreamParameters(*table);
    ReadPacketGroups(*table, stream);
    ReadPayloadLayout(*table, stream);
    return stream;
}

} // namespace

std::vector<StreamConfig> LoadStreamConfig(const std::string& path)
{
    try {
        const auto config = toml::parse_file(path);
        if (config.size() != 1 || !config["streams"].is_array()) {
            throw std::runtime_error("expected only [[streams]] tables");
        }
        std::vector<StreamConfig> streams;
        std::unordered_set<std::string> names, topics, queues;
        for (const auto& item : *config["streams"].as_array()) {
            auto stream = ReadStream(item);
            if (!names.insert(stream.name).second || !topics.insert(stream.topic).second ||
                !queues.insert(stream.device + ":" + std::to_string(stream.queueId)).second) {
                throw std::runtime_error("duplicate stream name, topic or device/queue pair");
            }
            streams.push_back(std::move(stream));
        }
        if (streams.empty()) {
            throw std::runtime_error("no streams configured");
        }
        return streams;
    } catch (const std::exception& error) {
        throw std::runtime_error(path + ": " + error.what());
    }
}
} // namespace dma_data_manager
