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

#include "engine/extension/extension_loader.h"
#include "extension_api/ibmw_extension_main.h"

namespace ibmw::runtime::core::extension {

using ExtEntryFunc = ibmw_ext_entry_v3_t (*)();

static constexpr const char* EXT_ENTRY_FUNC_NAME = "IbmwExtEntryV3";
// Entry points of earlier extension ABIs. They are only looked up to explain
// the rejection and are never called.
static constexpr const char* OLD_EXT_ENTRY_FUNC_NAMES[] = {"IbmwExtEntryV2", "IbmwExtEntry"};

void ExtensionLoader::LoadExtension(std::string_view extPath)
{
    MW_REQUIRE(!dynamic_lib_.IsLoaded() && extension_ptr_ == nullptr,
               "Extension loader already owns lib {}; unload it before loading {}.", ext_path_, extPath);

    ext_path_ = extPath;

    MW_REQUIRE(dynamic_lib_.Load(ext_path_), "Load dynamic lib failed, lib path {}, error info {}", ext_path_,
               ibmw::common::util::DynamicLib::GetErr());

    try {
        auto* entrySym = dynamic_lib_.GetSymbol(EXT_ENTRY_FUNC_NAME);
        if (entrySym == nullptr) {
            for (const char* oldName : OLD_EXT_ENTRY_FUNC_NAMES) {
                MW_REQUIRE(dynamic_lib_.GetSymbol(oldName) == nullptr,
                           "Extension lib {} exports '{}' from an older IBMW extension ABI; "
                           "rebuild it against this IBMW (extension ABI {}).",
                           ext_path_, oldName, kIbmwExtensionAbiVersionV3);
            }
            MW_REQUIRE(false, "Cannot find symbol '{}' in lib {}.", EXT_ENTRY_FUNC_NAME, ext_path_);
        }

        const auto entry = reinterpret_cast<ExtEntryFunc>(entrySym)();
        MW_REQUIRE(entry.abi_version == kIbmwExtensionAbiVersionV3,
                   "Extension ABI version mismatch in lib {}: expected {}, got {}.", ext_path_,
                   kIbmwExtensionAbiVersionV3, entry.abi_version);
        MW_REQUIRE(entry.struct_size == sizeof(ibmw_ext_entry_v3_t),
                   "Extension ABI descriptor size mismatch in lib {}: expected {}, got {}.", ext_path_,
                   sizeof(ibmw_ext_entry_v3_t), entry.struct_size);
        MW_REQUIRE(entry.create != nullptr, "Extension entry has null create function in lib {}.", ext_path_);
        MW_REQUIRE(entry.destroy != nullptr, "Extension entry has null destroy function in lib {}.", ext_path_);
        destroy_func_ = entry.destroy;
        extension_ptr_ = entry.create();

        MW_REQUIRE(extension_ptr_ != nullptr, "Cannot create extension in lib {}.", ext_path_);
    } catch (...) {
        UnLoadExtension();
        throw;
    }
}

void ExtensionLoader::UnLoadExtension()
{
    if (!dynamic_lib_.IsLoaded()) {
        return;
    }

    if (extension_ptr_ != nullptr) {
        if (destroy_func_ != nullptr) {
            try {
                destroy_func_(extension_ptr_);
                extension_ptr_ = nullptr;
            } catch (...) {
                MW_FATAL(
                    "Destroy extension threw while unloading lib {}; the DSO "
                    "will remain mapped.",
                    ext_path_);
                extension_ptr_ = nullptr;
                destroy_func_ = nullptr;
                ext_path_.clear();
                dynamic_lib_.LeakHandle();
                return;
            }
        } else {
            MW_FATAL(
                "Destroy func is null while unloading lib {}; the DSO will "
                "remain mapped.",
                ext_path_);
            extension_ptr_ = nullptr;
            ext_path_.clear();
            dynamic_lib_.LeakHandle();
            return;
        }
    }

    extension_ptr_ = nullptr;
    destroy_func_ = nullptr;
    dynamic_lib_.Unload();
    ext_path_.clear();
}

} // namespace ibmw::runtime::core::extension
