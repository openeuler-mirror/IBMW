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

#include "record_playback_ext/storage/mcap_bag_reader.h"
#include "record_playback_ext/storage/bag_reader_util.h"
#include "record_playback_ext/storage/path_safety.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <queue>
#include <set>

#include "base/exception.h"
#include "mcap/reader.hpp"
#include "record_playback_ext/storage/compression_codec.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

std::string MetadataValue(const mcap::KeyValueMap& metadata, std::string_view key, std::string fallback = {})
{
    const auto found = metadata.find(std::string(key));
    return found == metadata.end() ? std::move(fallback) : found->second;
}

std::string SerializationType(const mcap::Channel& channel)
{
    auto serialization = MetadataValue(channel.metadata, "serialization_type", channel.messageEncoding);
    if (serialization == "cdr" && channel.messageEncoding == "cdr" &&
        !channel.metadata.contains("serialization_type")) {
        return "cdr";
    }
    return serialization;
}

std::string ChannelIdentity(std::string_view topic, std::string_view msgType, std::string_view serializationType,
                            std::string_view schemaHash)
{
    return std::string(topic) + '\0' + std::string(msgType) + '\0' + std::string(serializationType) + '\0' +
           std::string(schemaHash);
}

class MemoryReader final : public mcap::IReadable {
public:
    explicit MemoryReader(std::string data) : data_(std::move(data)) {}

    uint64_t size() const override { return data_.size(); }

    uint64_t read(std::byte** output, uint64_t offset, uint64_t size) override
    {
        if (offset >= data_.size()) {
            return 0;
        }
        const uint64_t available = data_.size() - offset;
        const uint64_t count = std::min(size, available);
        *output = reinterpret_cast<std::byte*>(data_.data() + offset);
        return count;
    }

private:
    std::string data_;
};

std::unique_ptr<MemoryReader> OpenMcap(const std::filesystem::path& path, std::string_view compressionMode,
                                       std::string_view compressionFormat, mcap::McapReader& reader)
{
    if (compressionMode == "file" && path.extension() == "." + std::string(compressionFormat)) {
        auto memory = std::make_unique<MemoryReader>(ReadCompressedFile(path, compressionFormat));
        const auto result = reader.open(*memory);
        MW_ASSERT(result.ok(), "Cannot open compressed MCAP '{}': {}.", path.string(), result.message);
        return memory;
    }
    const auto result = reader.open(path.string());
    MW_ASSERT(result.ok(), "Cannot open MCAP '{}': {}.", path.string(), result.message);
    return nullptr;
}

void LoadMcapReaderConfiguration(const std::filesystem::path& path, std::string& summaryMethod, std::string& readOrder)
{
    summaryMethod = "allow_fallback_scan";
    readOrder = "auto";
    if (path.empty()) {
        return;
    }
    const auto root = YAML::LoadFile(path.string());
    MW_ASSERT(root && root.IsMap(), "MCAP reader config must be a map.");
    for (const auto& entry : root) {
        MW_ASSERT(entry.first.IsScalar(), "MCAP reader config keys must be strings.");
        const std::string key = entry.first.as<std::string>();
        MW_ASSERT(key == "summary_method" || key == "read_order",
                  "Unknown MCAP reader config key '{}'. Supported keys are "
                  "summary_method and read_order.",
                  key);
        MW_ASSERT(entry.second.IsScalar(), "MCAP reader config '{}' must be a scalar string.", key);
        const std::string value = entry.second.as<std::string>();
        if (key == "summary_method") {
            MW_ASSERT(value == "no_fallback_scan" || value == "allow_fallback_scan" || value == "force_scan",
                      "Invalid MCAP summary_method '{}'.", value);
            summaryMethod = value;
        } else {
            MW_ASSERT(value == "auto" || value == "file" || value == "log_time", "Invalid MCAP read_order '{}'.",
                      value);
            readOrder = value;
        }
    }
}

mcap::ReadSummaryMethod McapSummaryMethod(std::string_view value)
{
    if (value == "no_fallback_scan") {
        return mcap::ReadSummaryMethod::NoFallbackScan;
    }
    if (value == "force_scan") {
        return mcap::ReadSummaryMethod::ForceScan;
    }
    return mcap::ReadSummaryMethod::AllowFallbackScan;
}

std::unordered_map<uint16_t, BagSchemaInfo> ReadFileSchemas(const mcap::McapReader& reader)
{
    std::unordered_map<uint16_t, BagSchemaInfo> fileSchemas;
    for (const auto& [id, schema] : reader.schemas()) {
        MW_ASSERT(schema != nullptr, "MCAP contains a null Schema.");
        MW_ASSERT(id <= std::numeric_limits<uint16_t>::max(), "MCAP schema ID {} is outside uint16 range.", id);
        const std::string schemaData(reinterpret_cast<const char*>(schema->data.data()), schema->data.size());
        const auto hash = ibmw::util::ComputeSchemaHash(schemaData);
        BagSchemaInfo schemaInfo{.id = static_cast<uint16_t>(id),
                                 .descriptor = {.schema_name = schema->name,
                                                .schema_encoding = schema->encoding,
                                                .schema_data = schemaData,
                                                .schema_hash = hash},
                                 .hash_valid = true};
        fileSchemas.emplace(static_cast<uint16_t>(id), schemaInfo);
    }
    return fileSchemas;
}

// QoS from the channel metadata, overridden by the QoS in metadata.yaml.
void ApplyChannelQos(BagChannelInfo& channelInfo, const mcap::Channel& channel, const YAML::Node* metadataChannel)
{
    for (const auto& [key, value] : channel.metadata) {
        constexpr std::string_view qosMetadataPrefix = "qos.";
        if (key.starts_with(qosMetadataPrefix)) {
            channelInfo.topic.qos.policies.emplace(key.substr(qosMetadataPrefix.size()), value);
        }
    }
    if (metadataChannel == nullptr) {
        return;
    }
    const auto qos = (*metadataChannel)["qos"];
    if (!qos || !qos.IsMap()) {
        return;
    }
    for (const auto& policy : qos) {
        channelInfo.topic.qos.policies[policy.first.as<std::string>()] = policy.second.as<std::string>();
    }
}

} // namespace

struct McapBagReader::OpenState {
    YAML::Node metadata;
    std::unordered_map<uint16_t, YAML::Node> metadata_channels;
    std::unordered_map<std::string, YAML::Node> metadata_channels_by_identity;
    std::vector<std::filesystem::path> files;
    std::vector<YAML::Node> file_metadata;
    std::unordered_map<std::string, size_t> schema_indices;
    std::unordered_map<std::string, size_t> channel_indices;
};

void McapBagReader::Open(const std::filesystem::path& bagPath, const ReaderOpenOptions& options)
{
    info_ = {};
    file_channels_.clear();
    file_payload_compressions_.clear();
    LoadMcapReaderConfiguration(options.storage_config_file, summary_method_, read_order_);

    const auto absolutePath = std::filesystem::absolute(bagPath);
    const bool directFile = std::filesystem::is_regular_file(absolutePath);
    OpenState state;
    if (!directFile) {
        ReadBagMetadata(absolutePath, state);
    } else {
        ReadDirectFileInfo(absolutePath);
    }
    MW_ASSERT(options.expected_storage_id.empty() || options.expected_storage_id == info_.storage_id,
              "Requested storage '{}' does not match bag storage '{}'.", options.expected_storage_id, info_.storage_id);
    MW_ASSERT(info_.storage_id == "mcap", "Storage '{}' is not supported by the MCAP reader.", info_.storage_id);

    IndexMetadataChannels(state);
    ListBagFiles(absolutePath, directFile, state);
    for (size_t fileIndex = 0; fileIndex < state.files.size(); ++fileIndex) {
        ReadFileSummary(fileIndex, state);
    }
    const auto& metadata = state.metadata;
    if (metadata && metadata.IsMap()) {
        info_.closed_cleanly =
            info_.closed_cleanly &&
            metadata["message_count"].as<uint64_t>(info_.message_count) == info_.message_count &&
            metadata["start_timestamp"].as<uint64_t>(info_.start_timestamp) == info_.start_timestamp &&
            metadata["end_timestamp"].as<uint64_t>(info_.end_timestamp) == info_.end_timestamp;
    }
}

void McapBagReader::ReadBagMetadata(const std::filesystem::path& absolutePath, OpenState& state)
{
    MW_ASSERT(std::filesystem::is_directory(absolutePath), "Bag path '{}' is neither a directory nor an MCAP file.",
              absolutePath.string());
    info_.bag_path = std::filesystem::canonical(absolutePath);
    const auto metadataPath = info_.bag_path / "metadata.yaml";
    MW_ASSERT(std::filesystem::is_regular_file(metadataPath), "Bag metadata '{}' does not exist.",
              metadataPath.string());
    const auto metadataRoot = YAML::LoadFile(metadataPath.string());
    state.metadata = metadataRoot["ibmw_bagfile_information"];
    const auto& metadata = state.metadata;
    MW_ASSERT(metadata && metadata.IsMap(), "Invalid IBMW bag metadata.");
    info_.version = metadata["version"].as<uint32_t>();
    info_.storage_id = metadata["storage_id"].as<std::string>();
    info_.closed_cleanly = metadata["closed_cleanly"].as<bool>(false);
    info_.error_message = metadata["error_message"].as<std::string>("");
    info_.dropped_message_count = metadata["dropped_message_count"].as<uint64_t>(0);
    info_.duplicate_message_count = metadata["duplicate_message_count"].as<uint64_t>(0);
    info_.compression_mode = metadata["compression_mode"].as<std::string>("none");
    info_.compression_format = metadata["compression_format"].as<std::string>("");
}

void McapBagReader::ReadDirectFileInfo(const std::filesystem::path& absolutePath)
{
    const std::string filename = absolutePath.filename().string();
    MW_ASSERT(
        absolutePath.extension() == ".mcap" || filename.ends_with(".mcap.zstd") || filename.ends_with(".mcap.lz4"),
        "Bag path '{}' is neither a directory nor an MCAP file.", absolutePath.string());
    info_.bag_path = std::filesystem::canonical(absolutePath);
    info_.version = 1;
    info_.storage_id = "mcap";
    info_.closed_cleanly = true;
    if (filename.ends_with(".mcap.zstd")) {
        info_.compression_mode = "file";
        info_.compression_format = "zstd";
    } else if (filename.ends_with(".mcap.lz4")) {
        info_.compression_mode = "file";
        info_.compression_format = "lz4";
    }
}

void McapBagReader::IndexMetadataChannels(OpenState& state)
{
    const auto channels = state.metadata["channels"];
    if (!channels || !channels.IsSequence()) {
        return;
    }
    for (const auto& channel : channels) {
        state.metadata_channels.emplace(channel["id"].as<uint16_t>(), channel);
        state.metadata_channels_by_identity.emplace(
            ChannelIdentity(channel["topic"].as<std::string>(), channel["msg_type"].as<std::string>(),
                            channel["serialization_type"].as<std::string>(),
                            channel["schema_hash"].as<std::string>("")),
            channel);
    }
}

void McapBagReader::ListBagFiles(const std::filesystem::path& absolutePath, bool directFile, OpenState& state) const
{
    if (directFile) {
        state.files.emplace_back(std::filesystem::canonical(absolutePath));
        state.file_metadata.emplace_back();
    } else {
        const auto fileNodes = state.metadata["files"];
        MW_ASSERT(fileNodes && fileNodes.IsSequence(), "Bag has no file list.");
        for (const auto& file : fileNodes) {
            const auto path = SafeBagFilePath(info_.bag_path, file["path"].as<std::string>());
            MW_ASSERT(std::filesystem::is_regular_file(path), "Bag data file '{}' does not exist.", path.string());
            state.files.emplace_back(std::filesystem::canonical(path));
            state.file_metadata.emplace_back(file);
        }
    }
    MW_ASSERT(!state.files.empty(), "Bag contains no MCAP files.");
}

void McapBagReader::AddFileInfo(const BagFileInfo& file)
{
    const bool hadMessages = info_.message_count != 0;
    info_.files.emplace_back(file);
    info_.message_count += file.message_count;
    info_.total_size += file.size;
    if (file.message_count == 0) {
        return;
    }
    if (!hadMessages) {
        info_.start_timestamp = file.start_timestamp;
        info_.end_timestamp = file.end_timestamp;
    } else {
        info_.start_timestamp = std::min(info_.start_timestamp, file.start_timestamp);
        info_.end_timestamp = std::max(info_.end_timestamp, file.end_timestamp);
    }
}

void McapBagReader::ReadFileSummary(size_t fileIndex, OpenState& state)
{
    const auto& path = state.files[fileIndex];
    const auto& fileMetadata = state.file_metadata[fileIndex];
    mcap::McapReader reader;
    [[maybe_unused]] auto memoryReader = OpenMcap(path, info_.compression_mode, info_.compression_format, reader);
    const auto summaryResult = reader.readSummary(McapSummaryMethod(summary_method_));
    MW_ASSERT(summaryResult.ok(), "Cannot read MCAP summary '{}': {}.", path.string(), summaryResult.message);
    info_.closed_cleanly = info_.closed_cleanly && reader.footer().has_value();
    const auto statistics = reader.statistics();
    MW_ASSERT(statistics.has_value(), "MCAP '{}' has no statistics.", path.string());

    BagFileInfo file{
        .path = path,
        .start_timestamp = statistics->messageStartTime,
        .end_timestamp = statistics->messageEndTime,
        .message_count = statistics->messageCount,
        .size = std::filesystem::file_size(path),
        .compression = fileMetadata && fileMetadata.IsMap()
                           ? fileMetadata["compression"].as<std::string>("none")
                           : (info_.compression_mode == "none" ? "none" : info_.compression_format),
        .split_reason = fileMetadata && fileMetadata.IsMap() ? fileMetadata["split_reason"].as<std::string>("") : ""};
    info_.closed_cleanly = info_.closed_cleanly && MetadataFileMatches(fileMetadata, file);
    AddFileInfo(file);

    const auto fileSchemas = ReadFileSchemas(reader);
    for (const auto& [id, channel] : reader.channels()) {
        MW_ASSERT(channel != nullptr, "MCAP contains a null Channel.");
        MW_ASSERT(
            id <= std::numeric_limits<uint16_t>::max() && channel->schemaId <= std::numeric_limits<uint16_t>::max(),
            "MCAP channel/schema ID exceeds uint16 range.");
        const auto schema = fileSchemas.find(static_cast<uint16_t>(channel->schemaId));
        MW_ASSERT(schema != fileSchemas.end(), "Channel '{}' references missing Schema {}.", channel->topic,
                  channel->schemaId);
        const uint64_t messageCount =
            statistics->channelMessageCounts.contains(id) ? statistics->channelMessageCounts.at(id) : 0;
        AddFileChannel(state, fileIndex, static_cast<uint16_t>(id), *channel, schema->second, messageCount);
    }
    reader.close();
}

const YAML::Node* McapBagReader::FindMetadataChannel(OpenState& state, uint16_t id, const std::string& identity)
{
    auto metadataChannel = state.metadata_channels_by_identity.find(identity);
    if (metadataChannel != state.metadata_channels_by_identity.end()) {
        return &metadataChannel->second;
    }
    const auto byId = state.metadata_channels.find(id);
    if (byId == state.metadata_channels.end()) {
        return nullptr;
    }
    return &state.metadata_channels_by_identity.emplace(identity, byId->second).first->second;
}

void McapBagReader::AddChannelSchema(OpenState& state, const BagSchemaInfo& fileSchema,
                                     const ibmw::util::SchemaDescriptor& descriptor)
{
    const bool hashValid = descriptor.schema_hash == ibmw::util::ComputeSchemaHash(descriptor.schema_data);
    auto schemaInfo = fileSchema;
    schemaInfo.descriptor = descriptor;
    schemaInfo.hash_valid = hashValid;
    const std::string schemaKey =
        descriptor.type_name + '\0' + descriptor.serialization_type + '\0' + descriptor.schema_hash;
    if (!state.schema_indices.contains(schemaKey)) {
        state.schema_indices.emplace(schemaKey, info_.schemas.size());
        info_.schemas.emplace_back(schemaInfo);
    }
}

void McapBagReader::AddFileChannel(OpenState& state, size_t fileIndex, uint16_t id, const mcap::Channel& channel,
                                   const BagSchemaInfo& fileSchema, uint64_t messageCount)
{
    const std::string msgType = MetadataValue(channel.metadata, "ibmw_msg_type", fileSchema.descriptor.schema_name);
    const std::string serialization = SerializationType(channel);
    const std::string advertisedHash =
        MetadataValue(channel.metadata, "schema_hash", fileSchema.descriptor.schema_hash);
    const YAML::Node* metadataChannel =
        FindMetadataChannel(state, id, ChannelIdentity(channel.topic, msgType, serialization, advertisedHash));
    auto descriptor = fileSchema.descriptor;
    descriptor.type_name = msgType;
    descriptor.serialization_type = serialization;
    descriptor.schema_hash = advertisedHash;
    AddChannelSchema(state, fileSchema, descriptor);

    BagChannelInfo channelInfo{.id = id,
                               .schema_id = static_cast<uint16_t>(channel.schemaId),
                               .topic = {.topic = channel.topic,
                                         .msg_type = msgType,
                                         .serialization_type = serialization,
                                         .schema = descriptor},
                               .message_count = messageCount};
    ApplyChannelQos(channelInfo, channel, metadataChannel);
    file_channels_.emplace(FileChannelKey{.file_index = fileIndex, .channel_id = id}, channelInfo);
    const std::string payloadCompression = MetadataValue(channel.metadata, "ibmw_payload_compression");
    if (!payloadCompression.empty()) {
        MW_ASSERT(payloadCompression == "zstd" || payloadCompression == "lz4",
                  "Channel '{}' uses unsupported payload compression '{}'.", channel.topic, payloadCompression);
        file_payload_compressions_.emplace(FileChannelKey{.file_index = fileIndex, .channel_id = id},
                                           payloadCompression);
    }
    const std::string channelKey = channelInfo.topic.topic + '\0' + channelInfo.topic.msg_type + '\0' +
                                   channelInfo.topic.serialization_type + '\0' + channelInfo.topic.schema.schema_hash;
    const auto existing = state.channel_indices.find(channelKey);
    if (existing == state.channel_indices.end()) {
        state.channel_indices.emplace(channelKey, info_.channels.size());
        info_.channels.emplace_back(std::move(channelInfo));
    } else {
        info_.channels[existing->second].message_count += channelInfo.message_count;
    }
}

struct McapBagReader::FileCursor {
    size_t file_index = 0;
    std::unique_ptr<MemoryReader> memory_reader;
    mcap::McapReader reader;
    std::unique_ptr<mcap::LinearMessageView> messages;
    std::optional<mcap::LinearMessageView::Iterator> iterator;
    std::optional<mcap::Status> read_error;
    std::optional<BagMessage> current;
};

bool McapBagReader::LoadCurrent(FileCursor& cursor) const
{
    MW_ASSERT(cursor.messages && cursor.iterator, "MCAP file cursor is not initialized.");
    if (*cursor.iterator == cursor.messages->end()) {
        MW_ASSERT(!cursor.read_error, "Cannot read MCAP messages from '{}': {}.",
                  info_.files[cursor.file_index].path.string(),
                  cursor.read_error ? cursor.read_error->message : "unknown error");
        cursor.current.reset();
        return false;
    }

    const auto& view = **cursor.iterator;
    MW_ASSERT(view.message.channelId <= std::numeric_limits<uint16_t>::max(),
              "MCAP message channel ID exceeds uint16 range.");
    const auto channel = file_channels_.find(
        FileChannelKey{.file_index = cursor.file_index, .channel_id = static_cast<uint16_t>(view.message.channelId)});
    MW_ASSERT(channel != file_channels_.end(), "Message references unknown Channel {}.", view.message.channelId);
    BagMessage message{.channel = channel->second,
                       .log_time = view.message.logTime,
                       .publish_time = view.message.publishTime,
                       .sequence = view.message.sequence,
                       .payload = MakeOwnedPayload(view.message.data, static_cast<size_t>(view.message.dataSize))};
    const auto payloadCompression = file_payload_compressions_.find(
        FileChannelKey{.file_index = cursor.file_index, .channel_id = static_cast<uint16_t>(view.message.channelId)});
    if (payloadCompression != file_payload_compressions_.end()) {
        message.payload =
            MakeOwnedPayload(DecompressBuffer(std::string_view(reinterpret_cast<const char*>(view.message.data),
                                                               static_cast<size_t>(view.message.dataSize)),
                                              payloadCompression->second));
    }
    cursor.current.emplace(std::move(message));
    return true;
}

mcap::ReadMessageOptions McapBagReader::CursorReadOptions(const mcap::McapReader& reader, const BagReadOptions& options,
                                                          const std::set<std::string>& selectedTopics) const
{
    mcap::ReadMessageOptions readOptions;
    readOptions.startTime = options.start_timestamp;
    readOptions.endTime = options.end_timestamp == 0 ? mcap::MaxTime : options.end_timestamp;
    const bool hasMessageIndexes = !reader.chunkIndexes().empty() &&
                                   std::all_of(reader.chunkIndexes().begin(), reader.chunkIndexes().end(),
                                               [](const auto& chunk) { return !chunk.messageIndexOffsets.empty(); });
    if (read_order_ == "file") {
        readOptions.readOrder = mcap::ReadMessageOptions::ReadOrder::FileOrder;
    } else if (read_order_ == "log_time") {
        readOptions.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
    } else {
        readOptions.readOrder = hasMessageIndexes ? mcap::ReadMessageOptions::ReadOrder::LogTimeOrder
                                                  : mcap::ReadMessageOptions::ReadOrder::FileOrder;
    }
    if (!selectedTopics.empty()) {
        readOptions.topicFilter = [&selectedTopics](std::string_view topic) {
            return selectedTopics.contains(std::string(topic));
        };
    }
    return readOptions;
}

std::unique_ptr<McapBagReader::FileCursor> McapBagReader::OpenCursor(size_t fileIndex, const BagReadOptions& options,
                                                                     const std::set<std::string>& selectedTopics) const
{
    auto cursor = std::make_unique<FileCursor>();
    cursor->file_index = fileIndex;
    cursor->memory_reader =
        OpenMcap(info_.files[fileIndex].path, info_.compression_mode, info_.compression_format, cursor->reader);
    const auto summaryResult = cursor->reader.readSummary(McapSummaryMethod(summary_method_));
    MW_ASSERT(summaryResult.ok(), "Cannot read MCAP summary for playback: {}.", summaryResult.message);
    const auto readOptions = CursorReadOptions(cursor->reader, options, selectedTopics);
    auto* cursorPtr = cursor.get();
    cursor->messages = std::make_unique<mcap::LinearMessageView>(cursor->reader.readMessages(
        [cursorPtr](const mcap::Status& status) {
            if (!status.ok() && !cursorPtr->read_error) {
                cursorPtr->read_error = status;
            }
        },
        readOptions));
    cursor->iterator.emplace(cursor->messages->begin());
    return cursor;
}

void McapBagReader::ReadMessages(const BagReadOptions& options, const MessageCallback& callback) const
{
    MW_ASSERT(callback, "Bag message callback cannot be empty.");
    const std::set<std::string> selectedTopics(options.topics.begin(), options.topics.end());

    struct PendingMessage {
        uint64_t log_time = 0;
        size_t file_index = 0;
        size_t cursor_index = 0;
    };
    const auto laterMessage = [](const PendingMessage& left, const PendingMessage& right) {
        if (left.log_time != right.log_time) {
            return left.log_time > right.log_time;
        }
        return left.file_index > right.file_index;
    };
    std::priority_queue<PendingMessage, std::vector<PendingMessage>, decltype(laterMessage)> pending(laterMessage);
    std::vector<std::unique_ptr<FileCursor>> cursors;
    cursors.reserve(info_.files.size());

    for (size_t fileIndex = 0; fileIndex < info_.files.size(); ++fileIndex) {
        auto cursor = OpenCursor(fileIndex, options, selectedTopics);
        const size_t cursorIndex = cursors.size();
        if (LoadCurrent(*cursor)) {
            pending.push(PendingMessage{
                .log_time = cursor->current->log_time, .file_index = fileIndex, .cursor_index = cursorIndex});
        }
        cursors.emplace_back(std::move(cursor));
    }

    while (!pending.empty()) {
        const auto next = pending.top();
        pending.pop();
        auto& cursor = *cursors[next.cursor_index];
        MW_ASSERT(cursor.current, "MCAP file cursor has no pending message.");
        auto message = std::move(*cursor.current);
        cursor.current.reset();
        if (!callback(std::move(message))) {
            return;
        }
        ++(*cursor.iterator);
        if (LoadCurrent(cursor)) {
            pending.push(PendingMessage{.log_time = cursor.current->log_time,
                                        .file_index = cursor.file_index,
                                        .cursor_index = next.cursor_index});
        }
    }
}

} // namespace ibmw::extensions::record_playback_extension
