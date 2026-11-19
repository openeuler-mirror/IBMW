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

#include "record_playback_ext/storage/bag_reader_factory.h"

#include <map>
#include <mutex>

#include "base/exception.h"
#include "record_playback_ext/storage/mcap_bag_reader.h"
#include "record_playback_ext/storage/sqlite_bag_reader.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

struct BagReaderPluginRegistry {
    std::mutex mutex;
    std::map<std::string, BagReaderPluginFactory> factories;
};

BagReaderPluginRegistry& Registry()
{
    static BagReaderPluginRegistry registry;
    return registry;
}

void EnsureBuiltinPlugins()
{
    static const bool registered = [] {
        auto& registry = Registry();
        std::lock_guard lock(registry.mutex);
        registry.factories.emplace("mcap", [] { return std::make_unique<McapBagReader>(); });
        registry.factories.emplace("sqlite3", [] { return std::make_unique<SqliteBagReader>(); });
        return true;
    }();
    static_cast<void>(registered);
}

std::string InferFileStorageId(const std::filesystem::path& path)
{
    const std::string filename = path.filename().string();
    if (path.extension() == ".db3") {
        return "sqlite3";
    }
    if (path.extension() == ".mcap" || filename.ends_with(".mcap.zstd") || filename.ends_with(".mcap.lz4")) {
        return "mcap";
    }
    return {};
}

} // namespace

void RegisterBagReaderPlugin(std::string storageId, BagReaderPluginFactory factory)
{
    EnsureBuiltinPlugins();
    MW_ASSERT(!storageId.empty(), "Bag Reader Plugin ID cannot be empty.");
    MW_ASSERT(factory, "Bag Reader Plugin '{}' has no factory.", storageId);
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    MW_ASSERT(registry.factories.emplace(storageId, std::move(factory)).second,
              "Bag Reader Plugin '{}' is already registered.", storageId);
}

std::unique_ptr<BagReader> CreateBagReader(const std::filesystem::path& bagPath, const ReaderOpenOptions& options)
{
    MW_ASSERT(options.storage_config_file.empty() || std::filesystem::is_regular_file(options.storage_config_file),
              "Reader storage config '{}' does not exist.", options.storage_config_file.string());
    const auto absolute = std::filesystem::absolute(bagPath);
    std::string storageId;
    if (std::filesystem::is_directory(absolute)) {
        const auto metadataPath = absolute / "metadata.yaml";
        MW_ASSERT(std::filesystem::is_regular_file(metadataPath), "Bag metadata '{}' does not exist.",
                  metadataPath.string());
        const auto root = YAML::LoadFile(metadataPath.string());
        storageId = root["ibmw_bagfile_information"]["storage_id"].as<std::string>();
    } else {
        MW_ASSERT(std::filesystem::is_regular_file(absolute), "Bag file '{}' does not exist.", absolute.string());
        storageId = InferFileStorageId(absolute);
        MW_ASSERT(!storageId.empty(), "Cannot infer Storage Plugin for bag file '{}'.", absolute.string());
    }
    MW_ASSERT(options.expected_storage_id.empty() || options.expected_storage_id == storageId,
              "Requested storage '{}' does not match bag storage '{}'.", options.expected_storage_id, storageId);
    EnsureBuiltinPlugins();
    BagReaderPluginFactory factory;
    {
        auto& registry = Registry();
        std::lock_guard lock(registry.mutex);
        const auto found = registry.factories.find(storageId);
        MW_ASSERT(found != registry.factories.end(), "No Reader Plugin for storage '{}'.", storageId);
        factory = found->second;
    }
    auto reader = factory();
    MW_ASSERT(reader != nullptr, "Bag Reader Plugin '{}' returned a null reader.", storageId);
    reader->Open(bagPath, options);
    return reader;
}

std::vector<std::string> AvailableBagReaderPlugins()
{
    EnsureBuiltinPlugins();
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    std::vector<std::string> result;
    result.reserve(registry.factories.size());
    for (const auto& [storageId, factory] : registry.factories) {
        static_cast<void>(factory);
        result.emplace_back(storageId);
    }
    return result;
}

} // namespace ibmw::extensions::record_playback_extension
