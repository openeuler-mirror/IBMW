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

#include "engine/module/module_bus.h"

#include <algorithm>
#include <chrono>

#include "cpp/module_base.h"
#include "cpp/util/string.h"
#include "engine/logger/crash_signal_handling.h"
#include "engine/logger/log_level_tool.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::module::ModuleBus::Options> {
    using Options = ibmw::runtime::core::module::ModuleBus::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["packages"] = YAML::Node();
        for (const auto& pkgOptions : rhs.pkgs_options) {
            Node pkgOptionsNode;
            pkgOptionsNode["path"] = pkgOptions.path;
            pkgOptionsNode["disable_modules"] = pkgOptions.disable_modules;
            pkgOptionsNode["enable_modules"] = pkgOptions.enable_modules;
            node["packages"].push_back(pkgOptionsNode);
        }

        node["modules"] = YAML::Node();
        for (const auto& moduleOptions : rhs.modules_options) {
            Node moduleOptionsNode;
            moduleOptionsNode["name"] = moduleOptions.name;
            moduleOptionsNode["enable"] = moduleOptions.enable;
            if (!moduleOptions.use_default_log_lvl) {
                moduleOptionsNode["log_level"] =
                    ibmw::runtime::core::logger::LogLevelTool::GetLogLevelName(moduleOptions.log_lvl);
            }

            if (!moduleOptions.cfg_file_path.empty()) {
                moduleOptionsNode["cfg_file_path"] = moduleOptions.cfg_file_path;
            }

            node["modules"].push_back(moduleOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["packages"] && node["packages"].IsSequence()) {
            for (const auto& pkgOptionsNode : node["packages"]) {
                Options::PkgLoaderOptions pkgOptions{.path = pkgOptionsNode["path"].as<std::string>()};

                if (pkgOptionsNode["disable_modules"]) {
                    pkgOptions.disable_modules = pkgOptionsNode["disable_modules"].as<std::vector<std::string>>();
                }

                if (pkgOptionsNode["enable_modules"]) {
                    pkgOptions.enable_modules = pkgOptionsNode["enable_modules"].as<std::vector<std::string>>();
                }

                rhs.pkgs_options.emplace_back(std::move(pkgOptions));
            }
        }

        if (node["modules"] && node["modules"].IsSequence()) {
            for (const auto& moduleOptionsNode : node["modules"]) {
                Options::ModuleOptions moduleOptions{.name = moduleOptionsNode["name"].as<std::string>()};

                if (moduleOptionsNode["enable"]) {
                    moduleOptions.enable = moduleOptionsNode["enable"].as<bool>();
                }

                if (moduleOptionsNode["log_level"]) {
                    moduleOptions.use_default_log_lvl = false;
                    moduleOptions.log_lvl = ibmw::runtime::core::logger::LogLevelTool::GetLogLevelFromName(
                        moduleOptionsNode["log_level"].as<std::string>());
                }

                if (moduleOptionsNode["cfg_file_path"]) {
                    moduleOptions.cfg_file_path = moduleOptionsNode["cfg_file_path"].as<std::string>();
                }

                rhs.modules_options.emplace_back(std::move(moduleOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::module {

using ibmw::extension::ModuleLifecycleFailure;
using ibmw::extension::ModuleLifecycleKind;
using ibmw::extension::ModuleLifecyclePhase;
using ibmw::extension::ModuleLifecycleResult;
using ibmw::extension::ModuleLifecycleStatus;

void ModuleBus::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(module_access_configurator_, "Module access configurator is not set before initialize.");

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Module bus can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // Load all dynamic libraries
    for (auto& pkgOptions : options_.pkgs_options) {
        auto moduleLoaderPtr = std::make_unique<PackageLoader>();
        moduleLoaderPtr->SetLogger(logger_ptr_);
        moduleLoaderPtr->LoadPkg(pkgOptions.path, pkgOptions.disable_modules, pkgOptions.enable_modules);

        MW_TRACE("Load pkg succeeded.\ncfg path: {}\nfull path: {}\nload modules: [{}]", pkgOptions.path,
                 moduleLoaderPtr->GetDynamicLib().GetLibFullPath(),
                 ibmw::common::util::JoinVec(moduleLoaderPtr->GetLoadedModuleNameList(), ","));

        pkgOptions.path = moduleLoaderPtr->GetDynamicLib().GetLibFullPath();

        package_loader_map_.emplace(pkgOptions.path, std::move(moduleLoaderPtr));
    }

    // The crash handler was installed by the logger subsystem before the
    // packages were loaded; record them so a crash in package code (from the
    // module Initialize() calls below on) names the package module.
    logger::CrashSignalHandling::RefreshModules();

    // Initialize the module directly registered
    for (const auto& item : registered_module_vec_) {
        const auto* modulePtr = item.second;

        MW_REQUIRE(modulePtr != nullptr, "Module point is null!");

        auto info = modulePtr->info(modulePtr->ctx);
        const std::string& moduleName = ibmw::util::ToStdString(info.module_name);

        auto moduleOptions = GetModuleOptions(moduleName);
        if (moduleOptions && !moduleOptions->enable) {
            continue;
        }

        // Check duplicate modules
        auto finditr = module_wrapper_map_.find(moduleName);
        MW_REQUIRE(finditr == module_wrapper_map_.end(), "Duplicate module '{}' in core and lib {}.", moduleName,
                   finditr->second->info.pkg_path);

        // Initialize module wrapper
        auto moduleWrapperPtr = std::make_unique<ModuleWrapper>(
            ModuleWrapper{.info = util::ModuleDetailInfo{.module_name = moduleName,
                                                         .pkg_path = item.first,
                                                         .major_version = info.major_version,
                                                         .minor_version = info.minor_version,
                                                         .patch_version = info.patch_version,
                                                         .build_version = info.build_version,
                                                         .author = ibmw::util::ToStdString(info.author),
                                                         .description = ibmw::util::ToStdString(info.description)},
                          .loader_ptr = nullptr,
                          .module_ptr = modulePtr,
                          .core_access_ptr = std::make_unique<CoreAccess>(info)});

        InitModule(moduleWrapperPtr.get());

        module_init_order_.emplace_back(moduleName);
        module_detail_info_vec_.emplace_back(&(moduleWrapperPtr->info));
        module_wrapper_map_.emplace(moduleName, std::move(moduleWrapperPtr));
    }

    // Initialize the module loaded by dynamic library
    for (const auto& moduleLoaderItr : package_loader_map_) {
        const auto& pkgPath = moduleLoaderItr.first;
        PackageLoader& moduleLoader = *(moduleLoaderItr.second);

        const auto& moduleNameList = moduleLoader.GetLoadedModuleNameList();
        for (const auto& moduleName : moduleNameList) {
            auto moduleOptions = GetModuleOptions(moduleName);
            if (moduleOptions && !moduleOptions->enable) {
                continue;
            }

            // Check duplicate modules
            MW_REQUIRE(module_wrapper_map_.find(moduleName) == module_wrapper_map_.end(),
                       "Duplicate module '{}' in lib {} and {}.", moduleName,
                       module_wrapper_map_.find(moduleName)->second->info.pkg_path, pkgPath);

            // Initialize module wrapper
            const auto* modulePtr = moduleLoader.GetModule(moduleName);

            MW_REQUIRE(modulePtr != nullptr, "Module point is null!");

            auto info = modulePtr->info(modulePtr->ctx);

            auto moduleWrapperPtr = std::make_unique<ModuleWrapper>(
                ModuleWrapper{.info = util::ModuleDetailInfo{.module_name = moduleName,
                                                             .pkg_path = pkgPath,
                                                             .major_version = info.major_version,
                                                             .minor_version = info.minor_version,
                                                             .patch_version = info.patch_version,
                                                             .build_version = info.build_version,
                                                             .author = ibmw::util::ToStdString(info.author),
                                                             .description = ibmw::util::ToStdString(info.description)},
                              .loader_ptr = &moduleLoader,
                              .module_ptr = modulePtr,
                              .core_access_ptr = std::make_unique<CoreAccess>(info)});

            InitModule(moduleWrapperPtr.get());

            module_init_order_.emplace_back(moduleName);
            module_detail_info_vec_.emplace_back(&(moduleWrapperPtr->info));
            module_wrapper_map_.emplace(moduleName, std::move(moduleWrapperPtr));
        }
    }

    optionsNode = options_;

    MW_INFO("[Modules] initialized");
}

void ModuleBus::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (const auto& moduleName : module_init_order_) {
        auto moduleWrapperMapItr = module_wrapper_map_.find(moduleName);

        MW_REQUIRE(moduleWrapperMapItr != module_wrapper_map_.end(), "Can not find module '{}'.", moduleName);

        const auto* modulePtr = moduleWrapperMapItr->second->module_ptr;

        RunLifecyclePhase(moduleName, ModuleLifecyclePhase::kStart, [this, &modulePtr, &moduleName] {
            bool startRet = modulePtr->run(modulePtr->ctx);
            MW_REQUIRE(startRet, "Start module '{}' failed.", moduleName);
        });

        MW_TRACE("Start module '{}' succeeded.", moduleName);
    }

    MW_INFO("[Modules] started");
}

void ModuleBus::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    MW_INFO("[Modules] stopped");

    // Execute Shutdown in reverse order
    for (auto itr = module_init_order_.rbegin(); itr != module_init_order_.rend(); ++itr) {
        const auto& moduleName = *itr;
        auto findItr = module_wrapper_map_.find(moduleName);

        if (findItr == module_wrapper_map_.end()) [[unlikely]] {
            MW_ERROR("Can not find module '{}'.", moduleName);
            continue;
        }

        MW_TRACE("Start shutdown module '{}'.", moduleName);
        // One misbehaving module must not keep the remaining ones running.
        try {
            findItr->second->module_ptr->stop(findItr->second->module_ptr->ctx);
        } catch (const std::exception& e) {
            MW_ERROR("Shutdown module '{}' threw: {}", moduleName, e.what());
        } catch (...) {
            MW_ERROR("Shutdown module '{}' threw an unknown exception.", moduleName);
        }
        MW_TRACE("Shutdown module '{}'.", moduleName);
    }

    module_wrapper_map_.clear();

    // package_loader_map_ cannot be cleaned up, many callbacks are registered from other dlls

    module_init_order_.clear();

    registered_module_vec_.clear();

    module_access_configurator_ = CoreAccessConfigurator();
}

void ModuleBus::BroadcastDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr)
{
    // (1) Pkg-mode: forward to each loaded dynamic package via typed-slot
    //     dispatch through the pkg ABI.
    for (auto& itr : package_loader_map_) {
        itr.second->BroadcastDriverSlot(slotId, driverPtr);
    }

    // (2) Standalone-mode: directly-registered modules receive the slot
    //     through their own optional set_driver_slot callback. Their ctx may
    //     belong to any language binding, so it is never cast here (CORE-024).
    for (auto& [pkg, moduleBase] : registered_module_vec_) {
        (void)pkg;
        if (moduleBase != nullptr && moduleBase->set_driver_slot != nullptr) {
            moduleBase->set_driver_slot(moduleBase->ctx, slotId, driverPtr);
        }
    }
}

void ModuleBus::RegisterModule(std::string_view pkg, const ibmw_module_base_t* module)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    MW_REQUIRE(module != nullptr, "Register invalid module");

    registered_module_vec_.emplace_back(pkg, module);
}

const ibmw_core_base_t* ModuleBus::CreateModule(std::string_view pkg, ibmw_module_info_t moduleInfo)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    const std::string& moduleName = ibmw::util::ToStdString(moduleInfo.module_name);

    // Manually create module, enable switch does not work

    // Check duplicate modules
    auto finditr = module_wrapper_map_.find(moduleName);
    MW_REQUIRE(finditr == module_wrapper_map_.end(), "Duplicate module '{}' in core and lib {}.", moduleName,
               finditr->second->info.pkg_path);

    // Initialize module wrapper
    auto moduleWrapperPtr = std::make_unique<ModuleWrapper>(
        ModuleWrapper{.info = util::ModuleDetailInfo{.module_name = moduleName,
                                                     .pkg_path = std::string(pkg),
                                                     .major_version = moduleInfo.major_version,
                                                     .minor_version = moduleInfo.minor_version,
                                                     .patch_version = moduleInfo.patch_version,
                                                     .build_version = moduleInfo.build_version,
                                                     .author = ibmw::util::ToStdString(moduleInfo.author),
                                                     .description = ibmw::util::ToStdString(moduleInfo.description)},
                      .loader_ptr = nullptr,
                      .module_ptr = nullptr,
                      .core_access_ptr = std::make_unique<CoreAccess>(moduleInfo)});

    const auto* coreBasePtr = moduleWrapperPtr->core_access_ptr->NativeHandle();

    InitModule(moduleWrapperPtr.get());

    module_detail_info_vec_.emplace_back(&(moduleWrapperPtr->info));
    module_wrapper_map_.emplace(moduleName, std::move(moduleWrapperPtr));

    return coreBasePtr;
}

void ModuleBus::RegisterCoreAccessConfigurator(CoreAccessConfigurator&& moduleAccessConfigurator)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    module_access_configurator_ = std::move(moduleAccessConfigurator);
}

const std::vector<std::string>& ModuleBus::GetModuleNameList() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    return module_init_order_;
}

const std::vector<const util::ModuleDetailInfo*>& ModuleBus::GetModuleDetailInfoList() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    return module_detail_info_vec_;
}

std::vector<ModuleLifecycleStatus> ModuleBus::GetModuleLifecycleStatuses() const
{
    std::lock_guard lock(lifecycle_mutex_);
    std::vector<ModuleLifecycleStatus> result;
    result.reserve(lifecycle_statuses_.size());
    for (const auto& [name, status] : lifecycle_statuses_) {
        result.push_back(status);
    }
    return result;
}

void ModuleBus::UpdateLifecycleResult(const std::string& moduleName, ModuleLifecyclePhase phase,
                                      ModuleLifecycleResult result, std::string reason)
{
    std::lock_guard lock(lifecycle_mutex_);
    auto& status = lifecycle_statuses_.at(moduleName);
    (phase == ModuleLifecyclePhase::kInitialize ? status.initialize : status.start) = result;
    if (result == ModuleLifecycleResult::kFailed) {
        status.failure = ModuleLifecycleFailure{.phase = phase, .reason = std::move(reason)};
    }
    status.updated_at_unix_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

void ModuleBus::RunLifecyclePhase(const std::string& moduleName, ModuleLifecyclePhase phase,
                                  const std::function<void()>& operation)
{
    UpdateLifecycleResult(moduleName, phase, ModuleLifecycleResult::kInProgress);
    try {
        operation();
    } catch (const std::exception& error) {
        UpdateLifecycleResult(moduleName, phase, ModuleLifecycleResult::kFailed, error.what());
        throw;
    } catch (...) {
        UpdateLifecycleResult(moduleName, phase, ModuleLifecycleResult::kFailed,
                              "Non-standard exception in module lifecycle callback.");
        throw;
    }
    UpdateLifecycleResult(moduleName, phase, ModuleLifecycleResult::kSucceeded);
}

std::optional<ModuleBus::Options::ModuleOptions> ModuleBus::GetModuleOptions(std::string_view moduleName)
{
    auto findModuleOptionsItr =
        std::find_if(options_.modules_options.begin(), options_.modules_options.end(),
                     [&moduleName](const auto& moduleOptions) { return moduleOptions.name == moduleName; });

    if (findModuleOptionsItr != options_.modules_options.end()) {
        return std::make_optional(*findModuleOptionsItr);
    }

    return {};
}

void ModuleBus::InitModule(ModuleWrapper* moduleWrapperPtr)
{
    const auto& moduleName = moduleWrapperPtr->info.module_name;
    const auto* modulePtr = moduleWrapperPtr->module_ptr;

    {
        std::lock_guard lock(lifecycle_mutex_);
        lifecycle_statuses_.insert_or_assign(
            moduleName,
            ModuleLifecycleStatus{
                .module_name = moduleName,
                .package_path = moduleWrapperPtr->info.pkg_path,
                .kind = modulePtr ? ModuleLifecycleKind::kManaged : ModuleLifecycleKind::kAppContext,
                .start = modulePtr ? ModuleLifecycleResult::kNotAttempted : ModuleLifecycleResult::kNotApplicable});
    }

    RunLifecyclePhase(
        moduleName, ModuleLifecyclePhase::kInitialize, [this, &moduleName, &moduleWrapperPtr, &modulePtr] {
            auto moduleOptions = GetModuleOptions(moduleName);
            auto& detailInfo = moduleWrapperPtr->info;
            if (moduleOptions) {
                detailInfo.log_lvl = moduleOptions->log_lvl;
                detailInfo.use_default_log_lvl = moduleOptions->use_default_log_lvl;
                detailInfo.cfg_file_path = moduleOptions->cfg_file_path;
            } else {
                options_.modules_options.emplace_back(
                    Options::ModuleOptions{.name = moduleName,
                                           .log_lvl = detailInfo.log_lvl,
                                           .use_default_log_lvl = detailInfo.use_default_log_lvl,
                                           .cfg_file_path = detailInfo.cfg_file_path});
            }

            module_access_configurator_(detailInfo, *(moduleWrapperPtr->core_access_ptr));

            // Initialize the module
            if (modulePtr != nullptr) {
                bool ret = modulePtr->setup(modulePtr->ctx, moduleWrapperPtr->core_access_ptr->NativeHandle());

                MW_REQUIRE(ret, "Init module '{}' failed.", moduleName);
            }
        });

    MW_TRACE("Init module '{}' succeeded.", moduleName);
}

std::list<std::pair<std::string, std::string>> ModuleBus::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::list<std::pair<std::string, std::string>> report;

    std::string moduleSummary;
    if (module_detail_info_vec_.empty()) {
        moduleSummary = "  (none)\n";
    } else {
        for (const auto& item : module_detail_info_vec_) {
            moduleSummary += "  " + item->module_name + " v" + std::to_string(item->major_version) + "." +
                             std::to_string(item->minor_version) + "." + std::to_string(item->patch_version) + "." +
                             std::to_string(item->build_version);
            if (!item->pkg_path.empty()) {
                moduleSummary += "  (" + item->pkg_path + ")";
            }
            moduleSummary += "\n";
        }
    }

    report.emplace_back(std::pair<std::string, std::string>{"Modules", moduleSummary});

    std::vector<std::string> unusedModuleOptionsVec;
    for (const auto& item : options_.modules_options) {
        auto finditr =
            std::find_if(module_detail_info_vec_.begin(), module_detail_info_vec_.end(),
                         [name = item.name](const util::ModuleDetailInfo* ptr) { return name == ptr->module_name; });

        if (finditr == module_detail_info_vec_.end()) {
            unusedModuleOptionsVec.emplace_back(item.name);
        }
    }

    if (!unusedModuleOptionsVec.empty()) {
        report.emplace_back(std::pair<std::string, std::string>{
            "Unused Module Options Warning", "  " + ibmw::common::util::JoinVec(unusedModuleOptionsVec, ", ") + "\n"});
    }

    return report;
}

} // namespace ibmw::runtime::core::module
