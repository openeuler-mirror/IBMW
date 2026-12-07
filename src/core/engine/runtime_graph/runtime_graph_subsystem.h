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
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "cpp/util/schema_support.h"
#include "cpp/util/type_support.h"
#include "engine/isubsystem.h"
#include "engine/runtime_graph/runtime_graph_agent.h"
#include "engine/runtime_graph/type_support_registry.h"
#include "engine/topic_io/runtime_tap_stream.h"
#include "extension_api/ibmw_extension_runtime.h"
#include "extension_api/ibmw_runtime_graph.h"

namespace ibmw::runtime::core {
class Engine;
}

namespace ibmw::runtime::core::runtime_graph {

class RuntimeGraphSubsystem final : public ISubsystem, public ibmw::extension::RuntimeGraphV1 {
public:
    struct Options {
        bool enabled = true;
        std::string runtime_id;
        std::filesystem::path registry_path = ibmw::extension::DefaultRuntimeRegistryPath();
        std::vector<std::string> type_support_pkgs;
    };

    RuntimeGraphSubsystem() = default;
    ~RuntimeGraphSubsystem() override = default;

    RuntimeGraphSubsystem(const RuntimeGraphSubsystem&) = delete;
    RuntimeGraphSubsystem& operator=(const RuntimeGraphSubsystem&) = delete;

    void Configure(Options options);
    void Configure(YAML::Node optionsNode);
    void ApplyFallbackOptions(const ibmw::extension::RuntimeGraphOptions& options) override;
    void SetEngine(ibmw::runtime::core::Engine* engine) noexcept { engine_ = engine; }

    void RegisterTypeSupportPackage(std::string packagePath);
    ibmw::util::TypeSupportRef FindTypeSupport(std::string_view msgType,
                                               std::string_view packagePath = {}) const override;
    std::string TypeSupportPackage(std::string_view msgType, std::string_view packagePath = {}) const override;
    std::optional<ibmw::util::SchemaDescriptor> FindSchema(std::string_view msgType,
                                                           std::string_view serializationType) const override;
    void HideModulePublishers(std::string moduleName) override;

    void SetStartTapHandler(RuntimeGraphAgent::StartTapHandler handler) override;
    void SetStopTapHandler(RuntimeGraphAgent::StopTapHandler handler) override;
    void SetStartPlaybackHandler(RuntimeGraphAgent::StartPlaybackHandler handler) override;
    void SetStopPlaybackHandler(RuntimeGraphAgent::StopPlaybackHandler handler) override;

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    // Capture app-mode contexts added after Initialize, before ModuleBus starts.
    void RefreshModuleList();
    // Capture app-mode RPC registrations before the Service subsystem starts.
    void RefreshServiceList();

    const RuntimeRegistration& Registration() const override;
    bool Enabled() const noexcept override { return options_.enabled; }
    const std::filesystem::path& RegistryPath() const noexcept override { return options_.registry_path; }

private:
    RuntimeRegistration BuildRegistration() const;
    void LoadConfiguredTypeSupportPackages();
    void DiscoverTypeSupportPackagesFromCatalog();

    Options options_;
    YAML::Node explicit_options_;
    ibmw::runtime::core::Engine* engine_ = nullptr;
    TypeSupportRegistry type_support_registry_;
    std::unordered_set<std::string> hidden_module_publishers_;
    RuntimeGraphAgent::StartTapHandler start_tap_handler_;
    RuntimeGraphAgent::StopTapHandler stop_tap_handler_;
    RuntimeGraphAgent::StartPlaybackHandler start_playback_handler_;
    RuntimeGraphAgent::StopPlaybackHandler stop_playback_handler_;
    std::unique_ptr<ibmw::extension::RuntimeV2> tap_runtime_;
    std::unique_ptr<topic_io::PublishTapCapability> publish_tap_;
    std::unique_ptr<topic_io::RuntimeTapServer> tap_server_;
    std::unique_ptr<RuntimeGraphAgent> agent_;
    RuntimeRegistration registration_;
    bool configured_ = false;
};

} // namespace ibmw::runtime::core::runtime_graph
