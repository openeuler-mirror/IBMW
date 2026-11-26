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

#include "cli_provider_loader.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#include "engine/dynamic_lib.h"
#include "extension_api/ibmw_cli_provider.h"
#include "yaml-cpp/yaml.h"

namespace {

std::filesystem::path ExecutableDirectory()
{
    constexpr size_t executablePathBufferSize = 4096;
    std::array<char, executablePathBufferSize> buffer{};
    const ssize_t size = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (size <= 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(std::string(buffer.data(), static_cast<size_t>(size))).parent_path();
}

std::filesystem::path DefaultCliConfigPath()
{
    if (const char* configured = std::getenv("IBMW_CLI_CONFIG"); configured != nullptr && configured[0] != '\0') {
        return std::filesystem::path(configured);
    }

    const auto executableDirectory = ExecutableDirectory();
    const auto adjacent = executableDirectory / "cli.yaml";
    if (std::filesystem::exists(adjacent)) {
        return adjacent;
    }
    const auto buildTree = executableDirectory.parent_path() / "cli.yaml";
    if (std::filesystem::exists(buildTree)) {
        return buildTree;
    }

    // Installed layout: <prefix>/bin/ibmw and <prefix>/share/ibmw/cli.yaml.
    return executableDirectory.parent_path() / "share" / "ibmw" / "cli.yaml";
}

std::string ReadString(ibmw_string_view_t value, std::string_view field)
{
    if (value.len != 0 && value.str == nullptr) {
        throw std::runtime_error(std::string("CLI ") + std::string(field) + " has a null string pointer.");
    }
    return std::string(value.str == nullptr ? "" : value.str, value.len);
}

struct LoadedCommand {
    std::string name;
    std::string description;
    ibmw_cli_command_invoke_v1_t invoke = nullptr;
};

struct LoadedProvider {
    ibmw::common::util::DynamicLib library;
    std::string path;
    std::string name;
    std::vector<LoadedCommand> commands;
};

std::filesystem::path ResolveProviderPath(const std::filesystem::path& configPath, std::string_view value)
{
    std::filesystem::path path(value);
    if (path.is_relative()) {
        path = configPath.parent_path() / path;
    }
    return path.lexically_normal();
}

// Reads the command table of a loaded provider; command names must be unique across all providers.
void ReadProviderCommands(LoadedProvider& provider, const ibmw_cli_entry_v1_t& entry,
                          std::set<std::string>& commandNames)
{
    constexpr size_t kMaxCommands = 256;
    if (entry.command_count > kMaxCommands || (entry.command_count != 0 && entry.commands == nullptr)) {
        throw std::runtime_error("CLI provider '" + provider.path + "' has an invalid command list.");
    }
    provider.commands.reserve(entry.command_count);
    for (size_t index = 0; index < entry.command_count; ++index) {
        const auto& command = entry.commands[index];
        LoadedCommand loaded{.name = ReadString(command.name, "command name"),
                             .description = ReadString(command.description, "command description"),
                             .invoke = command.invoke};
        if (loaded.name.empty() || loaded.invoke == nullptr) {
            throw std::runtime_error("CLI provider '" + provider.path + "' contains an invalid command descriptor.");
        }
        if (!commandNames.emplace(loaded.name).second) {
            throw std::runtime_error("Duplicate CLI command '" + loaded.name + "'.");
        }
        provider.commands.emplace_back(std::move(loaded));
    }
}

std::unique_ptr<LoadedProvider> LoadProvider(const std::filesystem::path& libraryPath,
                                             std::set<std::string>& commandNames)
{
    auto provider = std::make_unique<LoadedProvider>();
    provider->path = libraryPath.string();
    if (!provider->library.Load(provider->path)) {
        throw std::runtime_error("Cannot load CLI provider '" + provider->path +
                                 "': " + ibmw::common::util::DynamicLib::GetErr());
    }

    using EntryFunc = ibmw_cli_entry_v1_t (*)();
    auto* entrySymbol = provider->library.GetSymbol("IbmwCliEntryV1");
    if (entrySymbol == nullptr) {
        throw std::runtime_error("CLI provider '" + provider->path + "' does not export IbmwCliEntryV1.");
    }
    const auto entry = reinterpret_cast<EntryFunc>(entrySymbol)();
    if (entry.abi_version != kIbmwCliAbiVersionV1) {
        throw std::runtime_error("CLI provider '" + provider->path + "' ABI version mismatch.");
    }
    if (entry.struct_size != sizeof(ibmw_cli_entry_v1_t)) {
        throw std::runtime_error("CLI provider '" + provider->path + "' descriptor size mismatch.");
    }
    provider->name = ReadString(entry.provider_name, "provider name");
    if (provider->name.empty()) {
        throw std::runtime_error("CLI provider '" + provider->path + "' has an empty provider name.");
    }
    ReadProviderCommands(*provider, entry, commandNames);
    return provider;
}

std::vector<std::unique_ptr<LoadedProvider>> LoadProviders(const std::filesystem::path& configPath)
{
    YAML::Node root = YAML::LoadFile(configPath.string());
    if (!root.IsMap() || !root["providers"] || !root["providers"].IsSequence()) {
        throw std::runtime_error("CLI configuration must contain a 'providers' sequence.");
    }

    std::vector<std::unique_ptr<LoadedProvider>> providers;
    std::set<std::string> commandNames;
    for (const auto& providerNode : root["providers"]) {
        if (!providerNode.IsMap() || !providerNode["library"] || !providerNode["library"].IsScalar()) {
            throw std::runtime_error("Each CLI provider requires a scalar 'library' path.");
        }
        const auto libraryPath = ResolveProviderPath(configPath, providerNode["library"].as<std::string>());
        providers.emplace_back(LoadProvider(libraryPath, commandNames));
    }
    return providers;
}

const LoadedCommand* FindCommand(const std::vector<std::unique_ptr<LoadedProvider>>& providers,
                                 const std::string& commandName)
{
    for (const auto& provider : providers) {
        for (const auto& command : provider->commands) {
            if (command.name == commandName) {
                return &command;
            }
        }
    }
    return nullptr;
}

} // namespace

int RunCliCommandFromProviders(int argc, char** argv, const std::filesystem::path& configuredPath)
{
    if (argc < 1 || argv == nullptr || argv[0] == nullptr) {
        return CLI_COMMAND_NOT_FOUND;
    }

    const auto configPath = configuredPath.empty() ? DefaultCliConfigPath() : configuredPath;
    if (!std::filesystem::is_regular_file(configPath)) {
        std::cerr << "CLI configuration not found: '" << configPath.string() << "'.\n";
        return 1;
    }

    try {
        auto providers = LoadProviders(configPath);
        const LoadedCommand* command = FindCommand(providers, argv[0]);
        if (command != nullptr) {
            return command->invoke(argc, const_cast<const char* const *>(argv));
        }
    } catch (const std::exception& error) {
        std::cerr << "CLI provider loading failed: " << error.what() << '\n';
        return 1;
    }
    return CLI_COMMAND_NOT_FOUND;
}
