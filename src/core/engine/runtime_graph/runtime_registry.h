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

#include <filesystem>
#include <string_view>
#include <vector>

#include "engine/runtime_graph/runtime_registration.h"

namespace ibmw::runtime::core::runtime_graph {

class RuntimeRegistry {
public:
    explicit RuntimeRegistry(std::filesystem::path registryPath = ibmw::extension::DefaultRuntimeRegistryPath())
        : registry_path_(ibmw::extension::RuntimeRegistryDirectory(registryPath))
    {}

    std::vector<RuntimeRegistration> DiscoverLocalRuntimes() const;
    // Same live-runtime validation, without removing stale registrations/sockets.
    std::vector<RuntimeRegistration> InspectLocalRuntimes() const;
    std::vector<TopicAdvertisement> FindTopic(std::string_view topicName) const;

    const std::filesystem::path& RegistryPath() const noexcept { return registry_path_; }

private:
    std::vector<RuntimeRegistration> DiscoverLocalRuntimesImpl(bool cleanupStale) const;
    // Whether a parsed registration names a live Runtime; removes stale files when cleanupStale is set.
    bool AcceptRegistration(const RuntimeRegistration& registration, const std::filesystem::path& entryPath,
                            bool cleanupStale) const;
    static bool IsProcessAlive(int64_t pid) noexcept;

    std::filesystem::path registry_path_;
};

} // namespace ibmw::runtime::core::runtime_graph
