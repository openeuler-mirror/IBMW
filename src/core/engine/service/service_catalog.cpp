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

bool ServiceCatalog::RegisterServiceFunc(std::unique_ptr<ServiceFuncWrapper>&& service_func_wrapper_ptr)
{
    Key key{.func_name = service_func_wrapper_ptr->info.func_name,
            .pkg_path = service_func_wrapper_ptr->info.pkg_path,
            .module_name = service_func_wrapper_ptr->info.module_name};

    auto emplace_ret = service_func_wrapper_map_.try_emplace(key, std::move(service_func_wrapper_ptr));

    if (!emplace_ret.second) {
        MW_ERROR("Service func '{}' is registered repeatedly, module '{}', pkg path '{}'", key.func_name,
                 key.module_name, key.pkg_path);
        return false;
    }

    service_index_map_[key.func_name].emplace_back(emplace_ret.first->second.get());

    MW_TRACE("Service func '{}' is successfully registered, module '{}', pkg path '{}'", key.func_name, key.module_name,
             key.pkg_path);

    return true;
}

bool ServiceCatalog::RegisterClientFunc(std::unique_ptr<ClientFuncWrapper>&& client_func_wrapper_ptr)
{
    Key key{.func_name = client_func_wrapper_ptr->info.func_name,
            .pkg_path = client_func_wrapper_ptr->info.pkg_path,
            .module_name = client_func_wrapper_ptr->info.module_name};

    auto emplace_ret = client_func_wrapper_map_.try_emplace(key, std::move(client_func_wrapper_ptr));

    if (!emplace_ret.second) {
        MW_ERROR("Client func '{}' is registered repeatedly, module '{}', pkg path '{}'", key.func_name,
                 key.module_name, key.pkg_path);
        return false;
    }

    client_index_map_[key.func_name].emplace_back(emplace_ret.first->second.get());

    MW_TRACE("Client func '{}' is successfully registered, module '{}', pkg path '{}'", key.func_name, key.module_name,
             key.pkg_path);

    return true;
}

const ServiceFuncWrapper* ServiceCatalog::GetServiceFuncWrapperPtr(std::string_view func_name,
                                                                   std::string_view pkg_path,
                                                                   std::string_view module_name) const
{
    auto find_itr =
        service_func_wrapper_map_.find(Key{.func_name = func_name, .pkg_path = pkg_path, .module_name = module_name});

    if (find_itr != service_func_wrapper_map_.end()) {
        return find_itr->second.get();
    }

    return nullptr;
}

const ClientFuncWrapper* ServiceCatalog::GetClientFuncWrapperPtr(std::string_view func_name, std::string_view pkg_path,
                                                                 std::string_view module_name) const
{
    auto find_itr =
        client_func_wrapper_map_.find(Key{.func_name = func_name, .pkg_path = pkg_path, .module_name = module_name});

    if (find_itr != client_func_wrapper_map_.end()) {
        return find_itr->second.get();
    }

    return nullptr;
}

} // namespace ibmw::runtime::core::service
