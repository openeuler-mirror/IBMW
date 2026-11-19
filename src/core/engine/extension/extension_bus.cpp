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

#include "engine/extension/extension_bus.h"

#include "base/string_util.h"
#include "engine/extension/extension_runtime.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::extension::ExtensionBus::Options> {
    using Options = ibmw::runtime::core::extension::ExtensionBus::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["items"] = YAML::Node();
        for (const auto& extensionOptions : rhs.extensions_options) {
            Node extensionOptionsNode;
            extensionOptionsNode["name"] = extensionOptions.name;
            extensionOptionsNode["path"] = extensionOptions.path;
            extensionOptionsNode["options"] = extensionOptions.options;
            node["items"].push_back(extensionOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["items"] && node["items"].IsSequence()) {
            for (const auto& extensionOptionsNode : node["items"]) {
                auto extensionOptions =
                    Options::ExtensionOptions{.name = extensionOptionsNode["name"].as<std::string>(),
                                              .path = extensionOptionsNode["path"].as<std::string>()};

                if (extensionOptionsNode["options"]) {
                    extensionOptions.options = extensionOptionsNode["options"];
                } else {
                    extensionOptions.options = YAML::Node(YAML::NodeType::Null);
                }

                rhs.extensions_options.emplace_back(std::move(extensionOptions));
            }
        }
        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::extension {

EngineExtensionBase* ExtensionBus::LoadLibExtension(Options::ExtensionOptions& extensionOptions)
{
    // Loading extensions
    auto extLoaderPtr = std::make_unique<ExtensionLoader>();
    extLoaderPtr->SetLogger(logger_ptr_);
    extLoaderPtr->LoadExtension(extensionOptions.path);

    auto* extensionPtr = extLoaderPtr->GetExtension();

    auto extName = extensionPtr->Name();

    // Check the extension name. The extension is not initialized yet, so it
    // can be destroyed and its lib unloaded instead of leaking both.
    if (extName != extensionOptions.name) [[unlikely]] {
        std::string gotName(extName);
        extLoaderPtr->UnLoadExtension();
        MW_THROW("Require extension name '{}', but get extension name '{}' in lib {}.", extensionOptions.name, gotName,
                 extensionOptions.path);
    }

    extensionOptions.path = extLoaderPtr->GetDynamicLib().GetLibFullPath();

    extension_loader_vec_.emplace_back(std::move(extLoaderPtr));
    return extensionPtr;
}

void ExtensionBus::InitializeExtension(EngineExtensionBase* extensionPtr,
                                       const Options::ExtensionOptions& extensionOptions)
{
    // Initialize the extension
    bool ret = false;
    const auto requiredRuntimeAbi = extensionPtr->RequiredRuntimeAbi();
    MW_REQUIRE(requiredRuntimeAbi == 0 || requiredRuntimeAbi == ibmw::extension::kRuntimeAbiVersionV2,
               "Extension '{}' requires Runtime ABI {}, but this Core supports {}. "
               "Rebuild the extension with the matching Core headers.",
               extensionOptions.name, requiredRuntimeAbi, ibmw::extension::kRuntimeAbiVersionV2);
    if (requiredRuntimeAbi != 0) {
        if (!runtime_v2_) {
            runtime_v2_ = MakeExtensionRuntimeV2(*core_ptr_);
        }
        ret = extensionPtr->InitializeRuntime(runtime_v2_.get());
    } else {
        ret = extensionPtr->Initialize(core_ptr_);
    }
    if (!ret) [[unlikely]] {
        // Let the extension release whatever it acquired before failing; it is
        // not in used_extension_vec_, so Shutdown() below will not visit it.
        extensionPtr->Shutdown();
        MW_THROW("Init extension '{}' failed.", extensionOptions.name);
    }

    used_extension_vec_.emplace_back(extensionPtr);
    MW_TRACE("Load extension '{}' succeeded.", extensionOptions.name);
}

void ExtensionBus::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(core_ptr_, "Ibmw core point is not set before ExtensionBus initialize.");

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Extension bus can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    auto tmpRegisteredExtVec = registered_extension_vec_;

    // Load and initialize all extensions
    for (auto& extensionOptions : options_.extensions_options) {
        // Check duplicate extension name
        auto finditr = std::find_if(options_.extensions_options.begin(), options_.extensions_options.end(),
                                    [&extensionOptions](const auto& op) {
                                        if (&extensionOptions == &op) {
                                            return false;
                                        }
                                        return op.name == extensionOptions.name;
                                    });
        MW_REQUIRE(finditr == options_.extensions_options.end(), "Duplicate extension name {}", extensionOptions.name);

        EngineExtensionBase* extensionPtr = nullptr;

        if (!extensionOptions.path.empty()) {
            extensionPtr = LoadLibExtension(extensionOptions);
        } else {
            // Find in directly registered extensions
            auto finditr = std::find_if(
                tmpRegisteredExtVec.begin(), tmpRegisteredExtVec.end(),
                [&extensionOptions](const EngineExtensionBase* ext) { return ext->Name() == extensionOptions.name; });

            MW_REQUIRE(finditr != tmpRegisteredExtVec.end(), "Can not find extension {}", extensionOptions.name);

            extensionPtr = *finditr;

            tmpRegisteredExtVec.erase(finditr);
        }

        InitializeExtension(extensionPtr, extensionOptions);
    }

    if (!tmpRegisteredExtVec.empty()) {
        std::vector<std::string> unconfiguredExtensions;
        unconfiguredExtensions.reserve(tmpRegisteredExtVec.size());
        for (auto* itr : tmpRegisteredExtVec) {
            unconfiguredExtensions.emplace_back(itr->Name());
        }
        MW_THROW("Some extensions are not configured, {}", ibmw::common::util::JoinVec(unconfiguredExtensions, ","));
    }

    optionsNode = options_;

    MW_INFO("[Extensions] initialized");
}

void ExtensionBus::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    MW_INFO("[Extensions] started");
}

void ExtensionBus::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    MW_INFO("[Extensions] stopped");

    // Execute Shutdown in reverse initialization order, covering both loaded and
    // directly registered extensions.
    for (auto itr = used_extension_vec_.rbegin(); itr != used_extension_vec_.rend(); ++itr) {
        (*itr)->Shutdown();
    }

    // extension_loader_vec_ cannot be cleaned up, there are many callbacks registered from other dlls

    core_ptr_ = nullptr;
}

void ExtensionBus::RegisterExtension(EngineExtensionBase* extension)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    MW_REQUIRE(extension != nullptr, "Register invalid extension");

    registered_extension_vec_.emplace_back(extension);
}

void ExtensionBus::RegisterCorePtr(Engine* corePtr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    core_ptr_ = corePtr;
}

YAML::Node ExtensionBus::GetExtensionOptionsNode(std::string_view extName) const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    auto finditr = std::find_if(options_.extensions_options.begin(), options_.extensions_options.end(),
                                [extName](const auto& op) { return extName == op.name; });

    if (finditr != options_.extensions_options.end()) {
        return finditr->options;
    }

    return YAML::Node();
}

void ExtensionBus::UpdateExtensionOptionsNode(std::string_view extName, YAML::Node options)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    auto finditr = std::find_if(options_.extensions_options.begin(), options_.extensions_options.end(),
                                [extName](const auto& op) { return extName == op.name; });

    if (finditr != options_.extensions_options.end()) {
        finditr->options = options;
    }
}

std::list<std::pair<std::string, std::string>> ExtensionBus::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::string extSummary;
    if (options_.extensions_options.empty()) {
        extSummary = "  (none)\n";
    } else {
        for (const auto& extensionOptions : options_.extensions_options) {
            extSummary += "  " + extensionOptions.name + "  (" + extensionOptions.path + ")\n";
        }
    }

    std::list<std::pair<std::string, std::string>> report{{"Extensions", extSummary}};

    for (const auto& extensionPtr : used_extension_vec_) {
        report.splice(report.end(), extensionPtr->GenInitializationReport());
    }

    return report;
}

const std::vector<EngineExtensionBase*>& ExtensionBus::GetUsedExtension() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return used_extension_vec_;
}

} // namespace ibmw::runtime::core::extension
