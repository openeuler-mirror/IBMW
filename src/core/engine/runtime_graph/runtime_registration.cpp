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

#include "engine/runtime_graph/runtime_registration.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include <unistd.h>

#include "base/exception.h"
#include "engine/runtime_graph/runtime_protocol.h"
#include "engine/runtime_graph/runtime_directory.h"

namespace ibmw::runtime::core::runtime_graph {

namespace {
constexpr size_t MAX_RUNTIME_ID_LENGTH = 128;
// /proc/<pid>/stat: "<pid> (<comm>) <state> ..."; fields after the command
// start at field 3 and the process start time is field 22.
constexpr size_t PROC_STAT_COMMAND_END_LENGTH = 2;
constexpr int PROC_STAT_FIRST_FIELD_AFTER_COMMAND = 3;
constexpr int PROC_STAT_START_TIME_FIELD = 22;
constexpr size_t MAX_TEMPORARY_FILE_ATTEMPTS = 64;
std::optional<uint64_t> ParsePositiveTicks(const std::string& value)
{
    try {
        size_t consumed = 0;
        const auto result = std::stoull(value, &consumed);
        if (consumed == value.size() && result > 0) {
            return result;
        }
    } catch (...) {
        // Not a number: treated as no value.
    }
    return std::nullopt;
}

} // namespace

bool IsValidRuntimeId(std::string_view value) noexcept
{
    // Runtime IDs are used as single path components for the registration,
    // control socket and lock files.  Keep the on-disk IPC namespace local to
    // the registry directory and reject traversal/separators at the protocol
    // boundary.
    if (value.empty() || value.size() > MAX_RUNTIME_ID_LENGTH || value == "." || value == "..") {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char ch) {
        const auto byte = static_cast<unsigned char>(ch);
        return std::isalnum(byte) || ch == '-' || ch == '_' || ch == '.';
    });
}

std::string GenerateRuntimeId(std::string_view requestedId, std::string_view executableName)
{
    std::string value = requestedId.empty() ? std::string(executableName) : std::string(requestedId);
    if (value.empty()) {
        value = "ibmw-runtime";
    }
    std::transform(value.begin(), value.end(), value.begin(), [](char ch) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        return std::isalnum(byte) || ch == '-' || ch == '_' ? ch : '-';
    });
    if (requestedId.empty()) {
        value += "-" + std::to_string(static_cast<int64_t>(::getpid()));
    }
    return value;
}

nlohmann::json RuntimeRegistrationToJson(const RuntimeRegistration& registration)
{
    nlohmann::json topics = nlohmann::json::array();
    for (const auto& topic : registration.topics) {
        topics.push_back(TopicAdvertisementToJson(topic));
    }
    nlohmann::json result{{"protocol_version", registration.protocol_version},
                          {"runtime_id", registration.runtime_id},
                          {"pid", registration.pid},
                          {"process_start_time_ticks", registration.process_start_time_ticks},
                          {"control_socket", registration.control_socket},
                          {"topics", std::move(topics)}};
    if (registration.modules) {
        result["modules"] = *registration.modules;
    }
    if (registration.services) {
        auto services = nlohmann::json::array();
        for (const auto& service : *registration.services) {
            services.push_back({{"endpoint_id", service.endpoint_id},
                                {"service_name", service.service_name},
                                {"request_type", service.request_type},
                                {"response_type", service.response_type},
                                {"module_name", service.module_name},
                                {"package_path", service.package_path},
                                {"available_drivers", service.available_drivers},
                                {"server", service.server},
                                {"hidden", service.hidden}});
        }
        result["services"] = std::move(services);
    }
    return result;
}

RuntimeRegistration RuntimeRegistrationFromJson(const nlohmann::json& value)
{
    MW_ASSERT(value.is_object(), "Runtime registration must be a JSON object.");
    RuntimeRegistration registration;
    registration.protocol_version = value.value("protocol_version", 0u);
    MW_ASSERT(registration.protocol_version == kRuntimeProtocolVersion,
              "Unsupported Runtime registration protocol version {}.", registration.protocol_version);
    registration.runtime_id = value.at("runtime_id").get<std::string>();
    registration.pid = value.at("pid").get<int64_t>();
    registration.process_start_time_ticks = value.at("process_start_time_ticks").get<uint64_t>();
    registration.control_socket = value.at("control_socket").get<std::string>();
    for (const auto& topic : value.at("topics")) {
        registration.topics.emplace_back(TopicAdvertisementFromJson(topic));
    }
    if (value.contains("modules")) {
        registration.modules = value.at("modules").get<std::vector<std::string>>();
        auto& modules = *registration.modules;
        std::sort(modules.begin(), modules.end());
        // Preserve ModuleBus names, including unnamed app-mode contexts.
        MW_ASSERT(std::adjacent_find(modules.begin(), modules.end()) == modules.end(),
                  "Runtime registration contains duplicate module names.");
    }
    if (value.contains("services")) {
        const auto& services = value.at("services");
        MW_ASSERT(services.is_array(), "Runtime services must be a JSON array.");
        registration.services.emplace();
        std::unordered_set<std::string> endpointIds;
        for (const auto& item : services) {
            ibmw::extension::ServiceAdvertisement service{
                .endpoint_id = item.at("endpoint_id").get<std::string>(),
                .service_name = item.at("service_name").get<std::string>(),
                .request_type = item.at("request_type").get<std::string>(),
                .response_type = item.at("response_type").get<std::string>(),
                .module_name = item.at("module_name").get<std::string>(),
                .package_path = item.at("package_path").get<std::string>(),
                .available_drivers = item.at("available_drivers").get<std::vector<std::string>>(),
                .server = item.at("server").get<bool>(),
                .hidden = item.at("hidden").get<bool>()};
            MW_ASSERT(!service.endpoint_id.empty() && !service.service_name.empty() && !service.request_type.empty() &&
                          !service.response_type.empty() && endpointIds.emplace(service.endpoint_id).second,
                      "Runtime registration contains an invalid or duplicate service endpoint.");
            registration.services->push_back(std::move(service));
        }
    }
    MW_ASSERT(!registration.runtime_id.empty() && registration.pid > 0 && registration.process_start_time_ticks > 0 &&
                  !registration.control_socket.empty() && IsValidRuntimeId(registration.runtime_id),
              "Runtime registration contains an invalid identity.");
    return registration;
}

std::optional<uint64_t> ReadProcessStartTimeTicks(int64_t pid)
{
    if (pid <= 0) {
        return std::nullopt;
    }
    std::ifstream input("/proc/" + std::to_string(pid) + "/stat");
    if (!input.is_open()) {
        return std::nullopt;
    }
    std::string line;
    std::getline(input, line);
    const auto commandEnd = line.rfind(')');
    if (commandEnd == std::string::npos || commandEnd + PROC_STAT_COMMAND_END_LENGTH >= line.size()) {
        return std::nullopt;
    }
    std::istringstream fields(line.substr(commandEnd + PROC_STAT_COMMAND_END_LENGTH));
    std::string value;
    for (int field = PROC_STAT_FIRST_FIELD_AFTER_COMMAND; field <= PROC_STAT_START_TIME_FIELD; ++field) {
        if (!(fields >> value)) {
            return std::nullopt;
        }
        if (field == PROC_STAT_START_TIME_FIELD) {
            return ParsePositiveTicks(value);
        }
    }
    return std::nullopt;
}

void WriteRuntimeRegistration(const RuntimeRegistration& registration, const std::filesystem::path& path)
{
    MW_ASSERT(registration.protocol_version == kRuntimeProtocolVersion,
              "Unsupported Runtime registration protocol version {}.", registration.protocol_version);
    MW_ASSERT(IsValidRuntimeId(registration.runtime_id), "Runtime registration contains an invalid runtime ID.");
    const auto registryDir = path.parent_path().lexically_normal();
    const auto registrationName = path.filename().string();
    const auto expectedRegistrationName = registration.runtime_id + ".json";
    const auto socketPath = std::filesystem::path(registration.control_socket);
    MW_ASSERT(registrationName == expectedRegistrationName &&
                  socketPath.filename() == registration.runtime_id + ".sock" &&
                  socketPath.parent_path().lexically_normal() == registryDir,
              "Runtime registration paths must stay within the registry directory.");
    const auto directory = OpenRuntimeDirectory(path.parent_path(), true);
    const auto payload = RuntimeRegistrationToJson(registration).dump(2) + '\n';
    static std::atomic<uint64_t> sequence{0};
    RuntimeFileDescriptor output;
    std::string temporary;
    for (size_t attempt = 0; attempt < MAX_TEMPORARY_FILE_ATTEMPTS; ++attempt) {
        temporary =
            registrationName + "." + std::to_string(::getpid()) + "." + std::to_string(sequence.fetch_add(1)) + ".tmp";
        output =
            RuntimeFileDescriptor(::openat(directory.Get(), temporary.c_str(),
                                           O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, PRIVATE_FILE_MODE));
        if (output.Get() >= 0) {
            break;
        }
        MW_ASSERT(errno == EEXIST, "Cannot create runtime registration temporary file.");
    }
    MW_ASSERT(output.Get() >= 0, "Cannot create a unique runtime registration temporary file.");
    try {
        size_t offset = 0;
        while (offset < payload.size()) {
            const auto written = ::write(output.Get(), payload.data() + offset, payload.size() - offset);
            if (written < 0 && errno == EINTR) {
                continue;
            }
            MW_ASSERT(written > 0, "Failed to write runtime registration.");
            offset += static_cast<size_t>(written);
        }
        MW_ASSERT(::renameat(directory.Get(), temporary.c_str(), directory.Get(), registrationName.c_str()) == 0,
                  "Failed to publish runtime registration.");
    } catch (...) {
        ::unlinkat(directory.Get(), temporary.c_str(), 0);
        throw;
    }
}

} // namespace ibmw::runtime::core::runtime_graph
