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
#include <unordered_map>

#include "record_playback_ext/storage/bag_reader.h"

namespace mcap {
struct Channel;
class McapReader;
struct ReadMessageOptions;
} // namespace mcap

namespace YAML {
class Node;
} // namespace YAML

namespace ibmw::extensions::record_playback_extension {

class McapBagReader final : public BagReader {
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

    void ReadBagMetadata(const std::filesystem::path& absolutePath, OpenState& state);
    void ReadDirectFileInfo(const std::filesystem::path& absolutePath);
    static void IndexMetadataChannels(OpenState& state);
    void ListBagFiles(const std::filesystem::path& absolutePath, bool directFile, OpenState& state) const;
    void AddFileInfo(const BagFileInfo& file);
    void ReadFileSummary(size_t fileIndex, OpenState& state);
    // Finds the metadata.yaml entry of a channel by identity, else by channel ID.
    static const YAML::Node* FindMetadataChannel(OpenState& state, uint16_t id, const std::string& identity);
    void AddChannelSchema(OpenState& state, const BagSchemaInfo& fileSchema,
                          const ibmw::util::SchemaDescriptor& descriptor);
    void AddFileChannel(OpenState& state, size_t fileIndex, uint16_t id, const mcap::Channel& channel,
                        const BagSchemaInfo& fileSchema, uint64_t messageCount);
    bool LoadCurrent(FileCursor& cursor) const;
    mcap::ReadMessageOptions CursorReadOptions(const mcap::McapReader& reader, const BagReadOptions& options,
                                               const std::set<std::string>& selectedTopics) const;
    std::unique_ptr<FileCursor> OpenCursor(size_t fileIndex, const BagReadOptions& options,
                                           const std::set<std::string>& selectedTopics) const;

    BagInfo info_;
    std::string summary_method_ = "allow_fallback_scan";
    std::string read_order_ = "auto";
    std::unordered_map<FileChannelKey, BagChannelInfo, FileChannelKeyHash> file_channels_;
    std::unordered_map<FileChannelKey, std::string, FileChannelKeyHash> file_payload_compressions_;
};

} // namespace ibmw::extensions::record_playback_extension
