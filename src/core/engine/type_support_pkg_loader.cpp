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

#include "engine/type_support_pkg_loader.h"

#include <string_view>

#include "base/exception.h"
#include "extension_api/type_support_package_validation.h"

namespace ibmw::runtime::core::util {

namespace package_check = ibmw::extension::type_support_package;

void TypeSupportPkgLoader::LoadTypeSupportPkg(std::string_view path)
{
    MW_ASSERT(TryLoadTypeSupportPkg(path), "Library '{}' is not a TypeSupport package: {}", path,
              ibmw::common::util::DynamicLib::GetErr());
}

bool TypeSupportPkgLoader::TryLoadTypeSupportPkg(std::string_view path)
{
    std::string candidate_path(path);
    // CORE-017: a refused library is an error, like in the extension loader.
    std::string dlopen_name;
    const auto untrusted = ibmw::common::util::CheckLibraryTrust(candidate_path, dlopen_name);
    MW_ASSERT(untrusted.empty(), "{}", untrusted);
    ibmw::common::util::DynamicLib candidate;
    if (!candidate.Load(candidate_path)) {
        return false;
    }

    auto* get_package_func = candidate.GetSymbol(package_check::kGetPackageV1FuncName);
    if (get_package_func == nullptr) {
        return false;
    }

    const auto validated =
        package_check::Validate(reinterpret_cast<package_check::GetPackageV1Func>(get_package_func)(), candidate_path);

    dynamic_lib_.Swap(candidate);
    path_ = std::move(candidate_path);
    type_support_array_ = validated.types;
    schema_support_array_ = validated.schemas;
    return true;
}

void TypeSupportPkgLoader::UnLoadTypeSupportPkg()
{
    if (!dynamic_lib_.IsLoaded()) {
        return;
    }

    type_support_array_ = {};
    schema_support_array_ = {};
    dynamic_lib_.Unload();
    path_.clear();
}

} // namespace ibmw::runtime::core::util
