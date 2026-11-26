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

#include "engine/runtime_graph/runtime_registry.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>

#include "engine/runtime_graph/runtime_protocol.h"
#include "engine/runtime_graph/runtime_directory.h"

namespace ibmw::runtime::core::runtime_graph {

std::vector<RuntimeRegistration> RuntimeRegistry::DiscoverLocalRuntimes() const
{
    return DiscoverLocalRuntimesImpl(true);
}

std::vector<RuntimeRegistration> RuntimeRegistry::InspectLocalRuntimes() const
{
    return DiscoverLocalRuntimesImpl(false);
}

namespace {

// Checks and reads the opened file: the entry may be replaced or grow after the lstat of the directory scan.
std::optional<RuntimeRegistration> ReadRegistrationEntry(int directoryFd, const std::filesystem::path& entryPath)
{
    const RuntimeFileDescriptor file(
        ::openat(directoryFd, entryPath.filename().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat fileStat {};
    if (file.Get() < 0 || ::fstat(file.Get(), &fileStat) != 0 || !S_ISREG(fileStat.st_mode) ||
        fileStat.st_uid != ::geteuid() || (fileStat.st_mode & GROUP_OTHER_PERMISSION_BITS) != 0) {
        return std::nullopt;
    }
    const auto data = ReadRuntimeFileBelow(file.Get(), kRuntimeMaxControlMessage);
    if (!data.has_value()) {
        return std::nullopt;
    }
    const auto value = nlohmann::json::parse(*data);
    return RuntimeRegistrationFromJson(value);
}

} // namespace

bool RuntimeRegistry::AcceptRegistration(const RuntimeRegistration& registration,
                                         const std::filesystem::path& entryPath, bool cleanupStale) const
{
    const auto expectedSocketName = registration.runtime_id + ".sock";
    const bool registrationNameMatches = entryPath.filename() == registration.runtime_id + ".json";
    const auto configuredSocket = std::filesystem::path(registration.control_socket);
    const auto registryDir = registry_path_.lexically_normal();
    const bool socketInRegistry = configuredSocket.filename() == expectedSocketName &&
                                  configuredSocket.parent_path().lexically_normal() == registryDir;
    const auto processStartTime = ReadProcessStartTimeTicks(registration.pid);
    struct stat socketStat {};
    const bool validSocket = socketInRegistry && ::lstat(configuredSocket.c_str(), &socketStat) == 0 &&
                             S_ISSOCK(socketStat.st_mode) && socketStat.st_uid == ::geteuid() &&
                             (socketStat.st_mode & GROUP_OTHER_PERMISSION_BITS) == 0;
    if (!registrationNameMatches || !socketInRegistry) {
        return false;
    }
    const bool stale = !IsProcessAlive(registration.pid) ||
                       (processStartTime.has_value() && *processStartTime != registration.process_start_time_ticks);
    if (stale) {
        if (!cleanupStale) {
            return false;
        }
        std::error_code error;
        if (socketInRegistry && socketStat.st_uid == ::geteuid() && S_ISSOCK(socketStat.st_mode) &&
            (socketStat.st_mode & GROUP_OTHER_PERMISSION_BITS) == 0) {
            std::filesystem::remove(configuredSocket, error);
        }
        std::filesystem::remove(entryPath, error);
        return false;
    }
    return processStartTime.has_value() && validSocket;
}

std::vector<RuntimeRegistration> RuntimeRegistry::DiscoverLocalRuntimesImpl(bool cleanupStale) const
{
    std::vector<RuntimeRegistration> result;
    if (!std::filesystem::exists(registry_path_)) {
        return result;
    }
    const auto root = OpenRuntimeDirectory(registry_path_.parent_path(), false);
    const auto directory = OpenRuntimeDirectory(registry_path_, false);

    for (const auto& entry : std::filesystem::directory_iterator(registry_path_)) {
        struct stat registrationStat {};
        if (::lstat(entry.path().c_str(), &registrationStat) != 0 || !S_ISREG(registrationStat.st_mode) ||
            registrationStat.st_uid != ::geteuid() || (registrationStat.st_mode & GROUP_OTHER_PERMISSION_BITS) != 0 ||
            entry.path().extension() != ".json") {
            continue;
        }
        try {
            auto registration = ReadRegistrationEntry(directory.Get(), entry.path());
            if (registration.has_value() && AcceptRegistration(*registration, entry.path(), cleanupStale)) {
                result.emplace_back(std::move(*registration));
            }
        } catch (...) {
            // Unreadable or unsupported data does not establish process death.
            continue;
        }
    }

    std::sort(result.begin(), result.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.runtime_id < rhs.runtime_id; });
    return result;
}

std::vector<TopicAdvertisement> RuntimeRegistry::FindTopic(std::string_view topicName) const
{
    std::vector<TopicAdvertisement> result;
    for (const auto& runtime : DiscoverLocalRuntimes()) {
        for (const auto& topic : runtime.topics) {
            if (topic.topic.topic == topicName) {
                result.emplace_back(topic);
            }
        }
    }
    return result;
}

bool RuntimeRegistry::IsProcessAlive(int64_t pid) noexcept
{
    if (pid <= 0) {
        return false;
    }
    if (::kill(static_cast<pid_t>(pid), 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

} // namespace ibmw::runtime::core::runtime_graph
