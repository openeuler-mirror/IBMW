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

#include "engine/service/service_catalog.h"

namespace ibmw::runtime::core::service {

bool ServiceCatalog::RegisterServiceFunc(std::unique_ptr<ServiceFuncWrapper>&& serviceFuncWrapperPtr)
{
    Key key{.func_name = serviceFuncWrapperPtr->info.func_name,
            .pkg_path = serviceFuncWrapperPtr->info.pkg_path,
            .module_name = serviceFuncWrapperPtr->info.module_name};

    auto emplaceRet = service_func_wrapper_map_.try_emplace(key, std::move(serviceFuncWrapperPtr));

    if (!emplaceRet.second) {
        MW_ERROR("Service func '{}' is registered repeatedly, module '{}', pkg path '{}'", key.func_name,
                 key.module_name, key.pkg_path);
        return false;
    }

    service_index_map_[key.func_name].emplace_back(emplaceRet.first->second.get());

    MW_TRACE("Service func '{}' is successfully registered, module '{}', pkg path '{}'", key.func_name, key.module_name,
             key.pkg_path);

    return true;
}

bool ServiceCatalog::RegisterClientFunc(std::unique_ptr<ClientFuncWrapper>&& clientFuncWrapperPtr)
{
    Key key{.func_name = clientFuncWrapperPtr->info.func_name,
            .pkg_path = clientFuncWrapperPtr->info.pkg_path,
            .module_name = clientFuncWrapperPtr->info.module_name};

    auto emplaceRet = client_func_wrapper_map_.try_emplace(key, std::move(clientFuncWrapperPtr));

    if (!emplaceRet.second) {
        MW_ERROR("Client func '{}' is registered repeatedly, module '{}', pkg path '{}'", key.func_name,
                 key.module_name, key.pkg_path);
        return false;
    }

    client_index_map_[key.func_name].emplace_back(emplaceRet.first->second.get());

    MW_TRACE("Client func '{}' is successfully registered, module '{}', pkg path '{}'", key.func_name, key.module_name,
             key.pkg_path);

    return true;
}

const ServiceFuncWrapper* ServiceCatalog::GetServiceFuncWrapperPtr(std::string_view funcName, std::string_view pkgPath,
                                                                   std::string_view moduleName) const
{
    auto findItr =
        service_func_wrapper_map_.find(Key{.func_name = funcName, .pkg_path = pkgPath, .module_name = moduleName});

    if (findItr != service_func_wrapper_map_.end()) {
        return findItr->second.get();
    }

    return nullptr;
}

const ClientFuncWrapper* ServiceCatalog::GetClientFuncWrapperPtr(std::string_view funcName, std::string_view pkgPath,
                                                                 std::string_view moduleName) const
{
    auto findItr =
        client_func_wrapper_map_.find(Key{.func_name = funcName, .pkg_path = pkgPath, .module_name = moduleName});

    if (findItr != client_func_wrapper_map_.end()) {
        return findItr->second.get();
    }

    return nullptr;
}

} // namespace ibmw::runtime::core::service
