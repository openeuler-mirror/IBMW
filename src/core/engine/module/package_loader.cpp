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

#include "engine/module/package_loader.h"
#include "cpp/util/string.h"
#include "pkg/pkg_main.h"

namespace ibmw::runtime::core::module {

using PkgEntryFunc = ibmw_pkg_entry_v2_t (*)();

static constexpr const char* PKG_ENTRY_FUNC_NAME = "IbmwPkgEntryV2";
// Entry point of the unversioned package ABI. Only looked up to explain the
// rejection; never called.
static constexpr const char* OLD_PKG_ENTRY_FUNC_NAME = "IbmwPkgEntry";

// The name list length is only known from get_module_num(); bounding it keeps
// a broken package from making the loader read far past its array.
static constexpr size_t MAX_MODULES_PER_PKG = 4096;

ibmw_pkg_entry_v2_t PackageLoader::ReadPkgEntry()
{
    // pkg ABI: typed-slot dispatch via IbmwPkgEntryV2().
    auto* entrySym = dynamic_lib_.GetSymbol(PKG_ENTRY_FUNC_NAME);
    if (entrySym == nullptr) {
        MW_REQUIRE(dynamic_lib_.GetSymbol(OLD_PKG_ENTRY_FUNC_NAME) == nullptr,
                   "Lib {} exports '{}' from an older IBMW package ABI; "
                   "rebuild it against this IBMW (package ABI {}).",
                   pkg_path_, OLD_PKG_ENTRY_FUNC_NAME, IBMW_PKG_ABI_VERSION_V2);
    }
    MW_REQUIRE(entrySym != nullptr, "Cannot find symbol '{}' in lib {}.", PKG_ENTRY_FUNC_NAME, pkg_path_);

    ibmw_pkg_entry_v2_t entry = ((PkgEntryFunc)entrySym)();
    MW_REQUIRE(entry.abi_version == IBMW_PKG_ABI_VERSION_V2 && entry.struct_size >= sizeof(ibmw_pkg_entry_v2_t),
               "Lib {} has package ABI version {} with struct_size {}; expected version {} and size at least {}. "
               "Rebuild it against this IBMW.",
               pkg_path_, entry.abi_version, entry.struct_size, IBMW_PKG_ABI_VERSION_V2, sizeof(ibmw_pkg_entry_v2_t));
    MW_REQUIRE(entry.get_module_num != nullptr && entry.get_module_name_list != nullptr &&
                   entry.create_module != nullptr && entry.destroy_module != nullptr,
               "pkg ABI entry has null mandatory callbacks in lib {}.", pkg_path_);
    return entry;
}

size_t PackageLoader::ReadModuleNames(const ibmw_pkg_entry_v2_t& entry)
{
    size_t moduleNum = entry.get_module_num();
    MW_REQUIRE(moduleNum > 0, "No module in lib {}.", pkg_path_);
    MW_REQUIRE(moduleNum <= MAX_MODULES_PER_PKG, "Lib {} reports {} modules, at most {} are supported.", pkg_path_,
               moduleNum, MAX_MODULES_PER_PKG);

    const ibmw_string_view_t* moduleNameArray = entry.get_module_name_list();
    MW_REQUIRE(moduleNameArray != nullptr, "Module name list is null in lib {}.", pkg_path_);

    // Check the module list
    module_name_vec_.reserve(moduleNum);
    for (size_t ii = 0; ii < moduleNum; ++ii) {
        auto moduleName = ibmw::util::ToStdStringView(moduleNameArray[ii]);
        MW_REQUIRE(!moduleName.empty(), "Module name index [{}] is empty in lib {}.", ii, pkg_path_);

        MW_REQUIRE(std::find(module_name_vec_.begin(), module_name_vec_.end(), moduleName) == module_name_vec_.end(),
                   "Module name '{}' repeated in lib {}.", moduleName, pkg_path_);

        module_name_vec_.emplace_back(moduleName);
    }
    return moduleNum;
}

void PackageLoader::SelectEnableOrDisable(const std::vector<std::string>& disableModules,
                                          const std::vector<std::string>& enableModules)
{
    // Before loading the module, check whether the enabled and disabled modules conflict (alarm only once)
    if (!disableModules.empty() && !enableModules.empty()) {
        MW_WARN(
            "Enabled modules and disabled modules are conflicted! Only enabled modules are loaded, disabled modules "
            "are ignored!\n");
        enable_or_disable_for_pkg_ = EnableOrDisable::kUseEnable;
    } else if (!disableModules.empty() && enableModules.empty()) {
        enable_or_disable_for_pkg_ = EnableOrDisable::kUseDisable;
    } else if (disableModules.empty() && !enableModules.empty()) {
        enable_or_disable_for_pkg_ = EnableOrDisable::kUseEnable;
    } else {
        enable_or_disable_for_pkg_ = EnableOrDisable::kUseNone;
    }
}

void PackageLoader::LoadPkg(std::string_view pkgPath, const std::vector<std::string>& disableModules,
                            const std::vector<std::string>& enableModules)
{
    pkg_path_ = pkgPath;

    MW_REQUIRE(dynamic_lib_.Load(pkg_path_), "Load dynamic lib failed, lib path {}, error info {}", pkg_path_,
               ibmw::common::util::DynamicLib::GetErr());

    const ibmw_pkg_entry_v2_t entry = ReadPkgEntry();

    auto* createModuleFn = entry.create_module;
    auto* destroyModuleFn = entry.destroy_module;
    set_driver_slot_func_ = entry.set_driver_slot;

    destroy_func_ = destroyModuleFn;

    const size_t moduleNum = ReadModuleNames(entry);

    // Loading module
    loaded_module_name_vec_.reserve(moduleNum);

    SelectEnableOrDisable(disableModules, enableModules);

    try {
        CreateModules(createModuleFn, disableModules, enableModules);
    } catch (...) {
        // The modules created so far would leak: nothing refers to them anymore.
        for (auto itr = loaded_module_name_vec_.rbegin(); itr != loaded_module_name_vec_.rend(); ++itr) {
            if (auto found = module_ptr_map_.find(*itr); found != module_ptr_map_.end()) {
                DestroyModule(found->second);
            }
        }
        module_ptr_map_.clear();
        loaded_module_name_vec_.clear();
        throw;
    }
}

void PackageLoader::CreateModules(CreateModuleFunc createModuleFn, const std::vector<std::string>& disableModules,
                                  const std::vector<std::string>& enableModules)
{
    for (size_t ii = 0; ii < module_name_vec_.size(); ++ii) {
        const auto& moduleName = module_name_vec_[ii];
        auto finditrDisable = std::find(disableModules.begin(), disableModules.end(), moduleName);
        auto finditrEnable = std::find(enableModules.begin(), enableModules.end(), moduleName);

        // If enable_or_disable_for_pkg_ selects the disabled module, it will skip the module in the disabled list when
        // it encounters the module in the disabled list.
        if (enable_or_disable_for_pkg_ == EnableOrDisable::kUseDisable && finditrDisable != disableModules.end()) {
            continue;
        }

        // If enable_or_disable_for_pkg_ selects the enable module, it will skip it if it encounters a module that is
        // not in the enable list.
        if (enable_or_disable_for_pkg_ == EnableOrDisable::kUseEnable && finditrEnable == enableModules.end()) {
            continue;
        }

        const ibmw_module_base_t* modulePtr = createModuleFn(ibmw::util::ToIbmwStringView(moduleName));

        MW_REQUIRE(modulePtr != nullptr, "Cannot create module '{}' in lib {}.", moduleName, pkg_path_);
        if (modulePtr->info == nullptr) [[unlikely]] {
            DestroyModule(modulePtr);
            MW_THROW("Module '{}' in lib {} has no info callback.", moduleName, pkg_path_);
        }

        auto moduleInfo = modulePtr->info(modulePtr->ctx);
        auto realModuleName = ibmw::util::ToStdStringView(moduleInfo.module_name);
        if (realModuleName != moduleName) [[unlikely]] {
            const std::string realName(realModuleName); // info may die with the module
            DestroyModule(modulePtr);
            MW_THROW("Require module name '{}', but get module name '{}' in lib {}.", moduleName, realName, pkg_path_);
        }

        loaded_module_name_vec_.emplace_back(moduleName);
        module_ptr_map_.emplace(moduleName, modulePtr);
    }
}

void PackageLoader::UnLoadPkg()
{
    if (!dynamic_lib_.IsLoaded()) {
        return;
    }

    for (auto& modulePtrItr : module_ptr_map_) {
        DestroyModule(modulePtrItr.second);
    }

    module_ptr_map_.clear();
    loaded_module_name_vec_.clear();
    module_name_vec_.clear();
    destroy_func_ = nullptr;

    dynamic_lib_.Unload();
}

const ibmw_module_base_t* PackageLoader::GetModule(std::string_view moduleName)
{
    auto finditr = module_ptr_map_.find(moduleName);
    if (finditr == module_ptr_map_.end()) {
        MW_ERROR("No module name '{}' in lib {}", moduleName, pkg_path_);
        return nullptr;
    }
    return finditr->second;
}

void PackageLoader::DestroyModule(const ibmw_module_base_t* modulePtr)
{
    if (modulePtr == nullptr) {
        MW_WARN("Destroy a null pointer!");
        return;
    }

    if (destroy_func_ == nullptr) {
        MW_WARN("Destroy func is null!");
        return;
    }

    destroy_func_(modulePtr);
}

void PackageLoader::BroadcastDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr)
{
    if (set_driver_slot_func_ == nullptr) {
        // Package without driver-injection callback. Silently skip.
        return;
    }
    for (const auto& moduleName : loaded_module_name_vec_) {
        set_driver_slot_func_(ibmw::util::ToIbmwStringView(moduleName), slotId, driverPtr);
    }
}

} // namespace ibmw::runtime::core::module
