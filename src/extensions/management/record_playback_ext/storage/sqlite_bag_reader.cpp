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

#include "record_playback_ext/storage/sqlite_bag_reader.h"
#include "record_playback_ext/storage/bag_reader_util.h"
#include "record_playback_ext/storage/path_safety.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <queue>
#include <set>

#include <sqlite3.h>

#include "base/exception.h"
#include "nlohmann/json.hpp"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

std::string ColumnText(sqlite3_stmt* statement, int column)
{
    const auto* value = sqlite3_column_text(statement, column);
    const int size = sqlite3_column_bytes(statement, column);
    return value == nullptr ? std::string{} : std::string(reinterpret_cast<const char*>(value), size);
}

uint16_t ReadId(sqlite3_stmt* statement, int column, std::string_view what)
{
    MW_ASSERT(sqlite3_column_type(statement, column) == SQLITE_INTEGER, "SQLite {} ID must be an integer.", what);
    const auto value = sqlite3_column_int64(statement, column);
    MW_ASSERT(value >= 0 && static_cast<uint64_t>(value) <= std::numeric_limits<uint16_t>::max(),
              "SQLite {} ID {} is outside uint16 range.", what, value);
    return static_cast<uint16_t>(value);
}

std::shared_ptr<ibmw::util::BufferArrayView> CopyBlob(sqlite3_stmt* statement, int column)
{
    const auto* data = static_cast<const uint8_t*>(sqlite3_column_blob(statement, column));
    const size_t size = static_cast<size_t>(sqlite3_column_bytes(statement, column));
    return MakeOwnedPayload(data, size);
}

int64_t ReadInteger(const YAML::Node& node, std::string_view name)
{
    MW_ASSERT(node.IsScalar(), "SQLite reader config '{}' must be an integer.", name);
    try {
        return node.as<int64_t>();
    } catch (const YAML::Exception&) {
        MW_ASSERT(false, "SQLite reader config '{}' must be an integer.", name);
    }
    return 0;
}

void LoadSqliteReaderConfiguration(const std::filesystem::path& path, int& busyTimeoutMs,
                                   std::vector<std::pair<std::string, int64_t>>& pragmas, bool& integrityCheck)
{
    busyTimeoutMs = 0;
    pragmas.clear();
    integrityCheck = true;
    if (path.empty()) {
        return;
    }
    const auto root = YAML::LoadFile(path.string());
    MW_ASSERT(root && root.IsMap(), "SQLite reader config must be a map.");
    for (const auto& entry : root) {
        MW_ASSERT(entry.first.IsScalar(), "SQLite reader config keys must be strings.");
        const std::string key = entry.first.as<std::string>();
        MW_ASSERT(key == "busy_timeout_ms" || key == "pragmas" || key == "integrity_check",
                  "Unknown SQLite reader config key '{}'. Supported keys are "
                  "busy_timeout_ms, pragmas and integrity_check.",
                  key);
        if (key == "integrity_check") {
            // PRAGMA quick_check reads the whole file; large trusted bags may skip
            // it (EXT-036).
            MW_ASSERT(entry.second.IsScalar(), "SQLite reader config 'integrity_check' must be a boolean.");
            integrityCheck = entry.second.as<bool>();
            continue;
        }
        if (key == "busy_timeout_ms") {
            const int64_t value = ReadInteger(entry.second, key);
            MW_ASSERT(value >= 0 && value <= static_cast<int64_t>(std::numeric_limits<int>::max()),
                      "SQLite busy_timeout_ms is outside the supported range.");
            busyTimeoutMs = static_cast<int>(value);
            continue;
        }

        MW_ASSERT(entry.second.IsMap(), "SQLite reader config 'pragmas' must be a map.");
        for (const auto& pragma : entry.second) {
            MW_ASSERT(pragma.first.IsScalar(), "SQLite PRAGMA names must be strings.");
            const std::string name = pragma.first.as<std::string>();
            MW_ASSERT(name == "cache_size" || name == "mmap_size",
                      "Unsupported SQLite reader PRAGMA '{}'. Supported PRAGMAs are "
                      "cache_size and mmap_size.",
                      name);
            const int64_t value = ReadInteger(pragma.second, "pragmas." + name);
            MW_ASSERT(name != "mmap_size" || value >= 0, "SQLite reader PRAGMA mmap_size cannot be negative.");
            pragmas.emplace_back(name, value);
        }
    }
}

void ApplySqliteReaderConfiguration(sqlite3* database, int busyTimeoutMs,
                                    const std::vector<std::pair<std::string, int64_t>>& pragmas)
{
    MW_ASSERT(sqlite3_busy_timeout(database, busyTimeoutMs) == SQLITE_OK,
              "Cannot apply SQLite reader busy_timeout_ms.");
    for (const auto& [name, value] : pragmas) {
        char* error = nullptr;
        const std::string sql = "PRAGMA " + name + "=" + std::to_string(value);
        const int result = sqlite3_exec(database, sql.c_str(), nullptr, nullptr, &error);
        const std::string message = error == nullptr ? "" : error;
        sqlite3_free(error);
        MW_ASSERT(result == SQLITE_OK, "Cannot apply SQLite reader PRAGMA '{}': {}.", name, message);
    }
}

// Finalizes a statement on scope exit, also when a check throws: an
// unfinalized statement makes sqlite3_close fail and leak the connection.
struct StatementGuard {
    sqlite3_stmt** statement;
    ~StatementGuard() { sqlite3_finalize(*statement); }
};

bool SqliteIntegrityOk(sqlite3* database)
{
    sqlite3_stmt* statement = nullptr;
    StatementGuard statementGuard{&statement};
    if (sqlite3_prepare_v2(database, "PRAGMA quick_check", -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    bool sawResult = false;
    bool valid = true;
    int result = SQLITE_ROW;
    while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
        sawResult = true;
        valid = valid && ColumnText(statement, 0) == "ok"; // may throw bad_alloc
    }
    return sawResult && valid && result == SQLITE_DONE;
}

// qos_json comes from the bag file: reject anything but a flat object of
// strings with an MW exception (EXT-036).
std::map<std::string, std::string> ParseQos(const std::string& text, uint16_t channelId)
{
    const auto json = nlohmann::json::parse(text, nullptr, false); // allow_exceptions = false
    MW_ASSERT(json.is_object(), "SQLite channel {} has invalid qos_json.", channelId);
    std::map<std::string, std::string> policies;
    for (const auto& [name, value] : json.items()) {
        MW_ASSERT(value.is_string(), "SQLite channel {} has a non-string qos policy '{}'.", channelId, name);
        policies.emplace(name, value.get<std::string>());
    }
    return policies;
}

BagFileInfo ReadFileStatistics(sqlite3* database, const std::filesystem::path& path, const YAML::Node& fileNode)
{
    BagFileInfo file{.path = path,
                     .size = std::filesystem::file_size(path),
                     .compression = "none",
                     .split_reason = fileNode ? fileNode["split_reason"].as<std::string>("") : ""};
    sqlite3_stmt* statistics = nullptr;
    StatementGuard statisticsGuard{&statistics};
    MW_ASSERT(sqlite3_prepare_v2(database,
                                 "SELECT COUNT(*),COALESCE(MIN(log_time),0),COALESCE(MAX(log_time),0) "
                                 "FROM messages",
                                 -1, &statistics, nullptr) == SQLITE_OK &&
                  statistics != nullptr,
              "Cannot prepare SQLite statistics query: {}.", sqlite3_errmsg(database));
    MW_ASSERT(sqlite3_step(statistics) == SQLITE_ROW, "Cannot read SQLite statistics.");
    enum StatisticsColumn : int { STATISTICS_COUNT, STATISTICS_START_TIME, STATISTICS_END_TIME };
    file.message_count = static_cast<uint64_t>(sqlite3_column_int64(statistics, STATISTICS_COUNT));
    file.start_timestamp = static_cast<uint64_t>(sqlite3_column_int64(statistics, STATISTICS_START_TIME));
    file.end_timestamp = static_cast<uint64_t>(sqlite3_column_int64(statistics, STATISTICS_END_TIME));
    return file;
}

// Counts the messages of each channel of one SQLite file.
class ChannelMessageCounter {
public:
    explicit ChannelMessageCounter(sqlite3* database) : database_(database)
    {
        // messages has no index on channel_id, so each COUNT(*) is a full scan.
        // With few channels one scan per channel is cheapest; beyond that one
        // GROUP BY pass wins despite its sort (measured crossover ~4, EXT-036).
        constexpr int64_t kPerChannelCountLimit = 3;
        Prepare("SELECT COUNT(*) FROM channels");
        MW_ASSERT(sqlite3_step(count_query_) == SQLITE_ROW, "Cannot count SQLite channels: {}.",
                  sqlite3_errmsg(database_));
        count_per_channel_ = sqlite3_column_int64(count_query_, 0) <= kPerChannelCountLimit;
        sqlite3_finalize(count_query_);
        count_query_ = nullptr;

        if (count_per_channel_) {
            Prepare("SELECT COUNT(*) FROM messages WHERE channel_id=?");
            return;
        }
        Prepare("SELECT channel_id,COUNT(*) FROM messages GROUP BY channel_id");
        int countResult = SQLITE_ROW;
        while ((countResult = sqlite3_step(count_query_)) == SQLITE_ROW) {
            if (sqlite3_column_type(count_query_, 0) != SQLITE_INTEGER) {
                continue;
            }
            channel_message_counts_[sqlite3_column_int64(count_query_, 0)] =
                static_cast<uint64_t>(sqlite3_column_int64(count_query_, 1));
        }
        MW_ASSERT(countResult == SQLITE_DONE, "Cannot count SQLite channel messages: {}.", sqlite3_errmsg(database_));
    }

    uint64_t Count(int64_t channelId)
    {
        if (!count_per_channel_) {
            const auto count = channel_message_counts_.find(channelId);
            return count == channel_message_counts_.end() ? 0 : count->second;
        }
        sqlite3_reset(count_query_);
        sqlite3_bind_int64(count_query_, 1, channelId);
        MW_ASSERT(sqlite3_step(count_query_) == SQLITE_ROW, "Cannot count SQLite channel messages: {}.",
                  sqlite3_errmsg(database_));
        return static_cast<uint64_t>(sqlite3_column_int64(count_query_, 0));
    }

private:
    void Prepare(const char* sql)
    {
        MW_ASSERT(
            sqlite3_prepare_v2(database_, sql, -1, &count_query_, nullptr) == SQLITE_OK && count_query_ != nullptr,
            "Cannot prepare SQLite channel count query: {}.", sqlite3_errmsg(database_));
    }

    sqlite3* database_;
    sqlite3_stmt* count_query_ = nullptr;
    // Member guard: also finalizes when a check in the constructor throws.
    StatementGuard count_query_guard_{&count_query_};
    bool count_per_channel_ = false;
    std::unordered_map<int64_t, uint64_t> channel_message_counts_;
};

} // namespace

struct SqliteBagReader::OpenState {
    YAML::Node metadata;
    std::vector<std::filesystem::path> files;
    std::vector<YAML::Node> file_nodes;
    std::unordered_map<std::string, size_t> schema_indices;
    std::unordered_map<std::string, size_t> channel_indices;
};

void SqliteBagReader::Open(const std::filesystem::path& bagPath, const ReaderOpenOptions& options)
{
    info_ = {};
    file_channels_.clear();
    LoadSqliteReaderConfiguration(options.storage_config_file, busy_timeout_ms_, pragmas_, integrity_check_);
    const auto absolutePath = std::filesystem::absolute(bagPath);
    const bool directFile = std::filesystem::is_regular_file(absolutePath);
    MW_ASSERT(std::filesystem::is_directory(absolutePath) || (directFile && absolutePath.extension() == ".db3"),
              "SQLite bag path '{}' is invalid.", absolutePath.string());
    info_.bag_path = std::filesystem::canonical(absolutePath);
    OpenState state;
    if (directFile) {
        info_.version = 1;
        info_.storage_id = "sqlite3";
        info_.closed_cleanly = false;
    } else {
        ReadBagMetadata(state);
    }
    MW_ASSERT(info_.storage_id == "sqlite3" &&
                  (options.expected_storage_id.empty() || options.expected_storage_id == "sqlite3"),
              "Requested Storage Plugin does not match SQLite3.");

    if (directFile) {
        state.files.emplace_back(std::filesystem::canonical(absolutePath));
        state.file_nodes.emplace_back();
    } else {
        for (const auto& file : state.metadata["files"]) {
            const auto path = SafeBagFilePath(info_.bag_path, file["path"].as<std::string>());
            MW_ASSERT(std::filesystem::is_regular_file(path), "Missing SQLite bag file.");
            state.files.emplace_back(std::filesystem::canonical(path));
            state.file_nodes.emplace_back(file);
        }
    }

    for (size_t fileIndex = 0; fileIndex < state.files.size(); ++fileIndex) {
        ReadFile(fileIndex, directFile, state);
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

void SqliteBagReader::ReadBagMetadata(OpenState& state)
{
    const auto metadataPath = info_.bag_path / "metadata.yaml";
    MW_ASSERT(std::filesystem::is_regular_file(metadataPath), "SQLite bag metadata does not exist.");
    const auto root = YAML::LoadFile(metadataPath.string());
    state.metadata = root["ibmw_bagfile_information"];
    const auto& metadata = state.metadata;
    MW_ASSERT(metadata && metadata.IsMap(), "Invalid SQLite bag metadata.");
    info_.version = metadata["version"].as<uint32_t>();
    info_.storage_id = metadata["storage_id"].as<std::string>();
    info_.closed_cleanly = metadata["closed_cleanly"].as<bool>(false);
    info_.error_message = metadata["error_message"].as<std::string>("");
    info_.dropped_message_count = metadata["dropped_message_count"].as<uint64_t>(0);
    info_.duplicate_message_count = metadata["duplicate_message_count"].as<uint64_t>(0);
    info_.compression_mode = metadata["compression_mode"].as<std::string>("none");
    info_.compression_format = metadata["compression_format"].as<std::string>("");
}

void SqliteBagReader::AddFileInfo(const BagFileInfo& file)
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

void SqliteBagReader::ReadFile(size_t fileIndex, bool directFile, OpenState& state)
{
    const auto& path = state.files[fileIndex];
    // sqlite3_open_v2 returns a connection also when it fails: closed by the
    // guard. close_v2 frees it even if a statement is still unfinalized.
    sqlite3* database = nullptr;
    struct DatabaseGuard {
        sqlite3** database;
        ~DatabaseGuard() { sqlite3_close_v2(*database); }
    } guard{&database};
    MW_ASSERT(sqlite3_open_v2(path.c_str(), &database, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
              "Cannot open SQLite bag file.");
    ApplySqliteReaderConfiguration(database, busy_timeout_ms_, pragmas_);
    if (integrity_check_) {
        MW_ASSERT(SqliteIntegrityOk(database), "SQLite integrity check failed for '{}'.", path.string());
        // A single file has no metadata: it counts as cleanly closed when it
        // passes the check, and stays unverified when the check is skipped.
        if (directFile) {
            info_.closed_cleanly = true;
        }
    }

    const BagFileInfo file = ReadFileStatistics(database, path, state.file_nodes[fileIndex]);
    info_.closed_cleanly = info_.closed_cleanly && MetadataFileMatches(state.file_nodes[fileIndex], file);
    AddFileInfo(file);

    const auto schemas = ReadSchemas(database, state);
    ReadChannels(database, fileIndex, schemas, state);
}

std::unordered_map<uint16_t, BagSchemaInfo> SqliteBagReader::ReadSchemas(sqlite3* database, OpenState& state)
{
    std::unordered_map<uint16_t, BagSchemaInfo> schemas;
    sqlite3_stmt* schemaQuery = nullptr;
    StatementGuard schemaQueryGuard{&schemaQuery};
    MW_ASSERT(sqlite3_prepare_v2(database,
                                 "SELECT id,type_name,serialization_type,schema_name,schema_encoding,"
                                 "schema_data,schema_hash FROM schemas ORDER BY id",
                                 -1, &schemaQuery, nullptr) == SQLITE_OK &&
                  schemaQuery != nullptr,
              "Cannot prepare SQLite schemas query: {}.", sqlite3_errmsg(database));
    int schemaResult = SQLITE_ROW;
    while ((schemaResult = sqlite3_step(schemaQuery)) == SQLITE_ROW) {
        BagSchemaInfo schema{.id = ReadId(schemaQuery, 0, "schema"),
                             .descriptor = {.type_name = ColumnText(schemaQuery, 1),
                                            .serialization_type = ColumnText(schemaQuery, 2),
                                            .schema_name = ColumnText(schemaQuery, 3),
                                            .schema_encoding = ColumnText(schemaQuery, 4),
                                            .schema_data = ColumnText(schemaQuery, 5),
                                            .schema_hash = ColumnText(schemaQuery, 6)}};
        schema.hash_valid =
            schema.descriptor.schema_hash == ibmw::util::ComputeSchemaHash(schema.descriptor.schema_data);
        MW_ASSERT(schemas.emplace(schema.id, schema).second, "SQLite file contains duplicate schema ID {}.", schema.id);
        const std::string key = schema.descriptor.type_name + '\0' + schema.descriptor.serialization_type + '\0' +
                                schema.descriptor.schema_hash;
        if (!state.schema_indices.contains(key)) {
            state.schema_indices.emplace(key, info_.schemas.size());
            info_.schemas.emplace_back(schema);
        }
    }
    MW_ASSERT(schemaResult == SQLITE_DONE, "Cannot read SQLite schemas: {}.", sqlite3_errmsg(database));
    return schemas;
}

void SqliteBagReader::AddChannel(BagChannelInfo&& channel, size_t fileIndex, OpenState& state)
{
    MW_ASSERT(file_channels_.emplace(FileChannelKey{.file_index = fileIndex, .channel_id = channel.id}, channel).second,
              "SQLite file contains duplicate channel ID {}.", channel.id);
    const std::string key = channel.topic.topic + '\0' + channel.topic.msg_type + '\0' +
                            channel.topic.serialization_type + '\0' + channel.topic.schema.schema_hash;
    const auto existing = state.channel_indices.find(key);
    if (existing == state.channel_indices.end()) {
        state.channel_indices.emplace(key, info_.channels.size());
        info_.channels.emplace_back(std::move(channel));
    } else {
        info_.channels[existing->second].message_count += channel.message_count;
    }
}

void SqliteBagReader::ReadChannels(sqlite3* database, size_t fileIndex,
                                   const std::unordered_map<uint16_t, BagSchemaInfo>& schemas, OpenState& state)
{
    ChannelMessageCounter counter(database);
    sqlite3_stmt* channelQuery = nullptr;
    StatementGuard channelQueryGuard{&channelQuery};
    MW_ASSERT(sqlite3_prepare_v2(database,
                                 "SELECT c.id,c.schema_id,c.topic,c.msg_type,c.serialization_type,"
                                 "c.qos_json FROM channels c ORDER BY c.id",
                                 -1, &channelQuery, nullptr) == SQLITE_OK &&
                  channelQuery != nullptr,
              "Cannot prepare SQLite channels query: {}.", sqlite3_errmsg(database));
    enum ChannelColumn : int {
        CHANNEL_ID,
        CHANNEL_SCHEMA_ID,
        CHANNEL_TOPIC,
        CHANNEL_MSG_TYPE,
        CHANNEL_SERIALIZATION_TYPE,
        CHANNEL_QOS_JSON,
    };
    int channelResult = SQLITE_ROW;
    while ((channelResult = sqlite3_step(channelQuery)) == SQLITE_ROW) {
        const auto schemaId = ReadId(channelQuery, CHANNEL_SCHEMA_ID, "schema");
        MW_ASSERT(schemas.contains(schemaId), "SQLite Channel has no Schema.");
        BagChannelInfo channel{.id = ReadId(channelQuery, CHANNEL_ID, "channel"),
                               .schema_id = schemaId,
                               .topic = {.topic = ColumnText(channelQuery, CHANNEL_TOPIC),
                                         .msg_type = ColumnText(channelQuery, CHANNEL_MSG_TYPE),
                                         .serialization_type = ColumnText(channelQuery, CHANNEL_SERIALIZATION_TYPE),
                                         .schema = schemas.at(schemaId).descriptor},
                               .message_count = 0};
        channel.message_count = counter.Count(channel.id);
        channel.topic.qos.policies = ParseQos(ColumnText(channelQuery, CHANNEL_QOS_JSON), channel.id);
        AddChannel(std::move(channel), fileIndex, state);
    }
    MW_ASSERT(channelResult == SQLITE_DONE, "Cannot read SQLite channels: {}.", sqlite3_errmsg(database));
}

struct SqliteBagReader::FileCursor {
    size_t file_index = 0;
    sqlite3* database = nullptr;
    sqlite3_stmt* query = nullptr;
    std::optional<BagMessage> current;

    ~FileCursor()
    {
        sqlite3_finalize(query);
        sqlite3_close_v2(database);
    }
};

bool SqliteBagReader::Advance(FileCursor& cursor, const std::set<std::string>& topics) const
{
    while (true) {
        const int result = sqlite3_step(cursor.query);
        if (result == SQLITE_DONE) {
            cursor.current.reset();
            return false;
        }
        MW_ASSERT(result == SQLITE_ROW, "Cannot read SQLite messages from '{}': {}.",
                  info_.files[cursor.file_index].path.string(), sqlite3_errmsg(cursor.database));
        const auto channelId = ReadId(cursor.query, 0, "channel");
        const auto sequenceValue = sqlite3_column_int64(cursor.query, 1);
        MW_ASSERT(sqlite3_column_type(cursor.query, 1) == SQLITE_INTEGER && sequenceValue >= 0 &&
                      static_cast<uint64_t>(sequenceValue) <= std::numeric_limits<uint32_t>::max(),
                  "SQLite message sequence is outside uint32 range.");
        const auto channel =
            file_channels_.find(FileChannelKey{.file_index = cursor.file_index, .channel_id = channelId});
        MW_ASSERT(channel != file_channels_.end(), "Unknown SQLite Channel.");
        if (!topics.empty() && !topics.contains(channel->second.topic.topic)) {
            continue;
        }
        cursor.current.emplace(BagMessage{.channel = channel->second,
                                          .log_time = static_cast<uint64_t>(sqlite3_column_int64(cursor.query, 2)),
                                          .publish_time = static_cast<uint64_t>(sqlite3_column_int64(cursor.query, 3)),
                                          .sequence = static_cast<uint32_t>(sequenceValue),
                                          .payload = CopyBlob(cursor.query, 4)});
        return true;
    }
}

std::unique_ptr<SqliteBagReader::FileCursor> SqliteBagReader::OpenCursor(size_t fileIndex,
                                                                         const BagReadOptions& options) const
{
    auto cursor = std::make_unique<FileCursor>();
    cursor->file_index = fileIndex;
    MW_ASSERT(sqlite3_open_v2(info_.files[fileIndex].path.c_str(), &cursor->database, SQLITE_OPEN_READONLY, nullptr) ==
                  SQLITE_OK,
              "Cannot open SQLite bag for playback.");
    ApplySqliteReaderConfiguration(cursor->database, busy_timeout_ms_, pragmas_);
    std::string sql =
        "SELECT channel_id,sequence,log_time,publish_time,payload FROM messages "
        "WHERE log_time>=?";
    if (options.end_timestamp != 0) {
        sql += " AND log_time<?";
    }
    sql += " ORDER BY log_time,id";
    MW_ASSERT(sqlite3_prepare_v2(cursor->database, sql.c_str(), -1, &cursor->query, nullptr) == SQLITE_OK,
              "Cannot prepare SQLite playback query for '{}': {}.", info_.files[fileIndex].path.string(),
              sqlite3_errmsg(cursor->database));
    enum PlaybackParameter : int { PLAYBACK_PARAM_START_TIME = 1, PLAYBACK_PARAM_END_TIME };
    MW_ASSERT(sqlite3_bind_int64(cursor->query, PLAYBACK_PARAM_START_TIME,
                                 static_cast<sqlite3_int64>(options.start_timestamp)) == SQLITE_OK,
              "Cannot bind SQLite playback start timestamp.");
    if (options.end_timestamp != 0) {
        MW_ASSERT(sqlite3_bind_int64(cursor->query, PLAYBACK_PARAM_END_TIME,
                                     static_cast<sqlite3_int64>(options.end_timestamp)) == SQLITE_OK,
                  "Cannot bind SQLite playback end timestamp.");
    }
    return cursor;
}

void SqliteBagReader::ReadMessages(const BagReadOptions& options, const MessageCallback& callback) const
{
    MW_ASSERT(callback, "SQLite message callback cannot be empty.");
    const std::set<std::string> topics(options.topics.begin(), options.topics.end());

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
        auto cursor = OpenCursor(fileIndex, options);
        const size_t cursorIndex = cursors.size();
        if (Advance(*cursor, topics)) {
            pending.push(PendingMessage{
                .log_time = cursor->current->log_time, .file_index = fileIndex, .cursor_index = cursorIndex});
        }
        cursors.emplace_back(std::move(cursor));
    }

    while (!pending.empty()) {
        const auto next = pending.top();
        pending.pop();
        auto& cursor = *cursors[next.cursor_index];
        MW_ASSERT(cursor.current, "SQLite file cursor has no pending message.");
        auto message = std::move(*cursor.current);
        cursor.current.reset();
        if (!callback(std::move(message))) {
            return;
        }
        if (Advance(cursor, topics)) {
            pending.push(PendingMessage{.log_time = cursor.current->log_time,
                                        .file_index = cursor.file_index,
                                        .cursor_index = next.cursor_index});
        }
    }
}

} // namespace ibmw::extensions::record_playback_extension
