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

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "record_playback_ext/storage/bag_reader.h"

struct sqlite3;

namespace ibmw::extensions::record_playback_extension {

class SqliteBagReader final : public BagReader {
public:
    void Open(const std::filesystem::path& bagPath, const ReaderOpenOptions& options = {}) override;
    void ReadMessages(const BagReadOptions& options, const MessageCallback& callback) const override;
    const BagInfo& Info() const noexcept override { return info_; }

private:
    struct FileChannelKey {
        size_t file_index = 0;
        uint16_t channel_id = 0;
        bool operator==(const FileChannelKey&) const = default;
    };

    struct FileChannelKeyHash {
        static constexpr size_t FILE_INDEX_SHIFT = 16; // above the 16-bit channel_id
        size_t operator()(const FileChannelKey& key) const noexcept
        {
            return (key.file_index << FILE_INDEX_SHIFT) ^ key.channel_id;
        }
    };

    struct OpenState;
    struct FileCursor;

    void ReadBagMetadata(OpenState& state);
    void AddFileInfo(const BagFileInfo& file);
    void ReadFile(size_t fileIndex, bool directFile, OpenState& state);
    std::unordered_map<uint16_t, BagSchemaInfo> ReadSchemas(sqlite3* database, OpenState& state);
    void ReadChannels(sqlite3* database, size_t fileIndex, const std::unordered_map<uint16_t, BagSchemaInfo>& schemas,
                      OpenState& state);
    void AddChannel(BagChannelInfo&& channel, size_t fileIndex, OpenState& state);
    bool Advance(FileCursor& cursor, const std::set<std::string>& topics) const;
    std::unique_ptr<FileCursor> OpenCursor(size_t fileIndex, const BagReadOptions& options) const;

    BagInfo info_;
    int busy_timeout_ms_ = 0;
    std::vector<std::pair<std::string, int64_t>> pragmas_;
    bool integrity_check_ = true;
    std::unordered_map<FileChannelKey, BagChannelInfo, FileChannelKeyHash> file_channels_;
};

} // namespace ibmw::extensions::record_playback_extension
