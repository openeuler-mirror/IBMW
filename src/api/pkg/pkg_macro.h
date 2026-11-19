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

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "cpp/module_base.h"
#include "cpp/util/string.h"
#include "pkg/pkg_main.h"

// ---------------------------------------------------------------------------
// IBMW_PKG_MAIN — generates the single package entry point IbmwPkgEntryV2().
//
// Usage:
//   static std::tuple<std::string_view, std::function<ibmw::Module*()>>
//       ibmw_module_register_array[]{
//           {"ModuleName", []() -> ibmw::Module* { return new MyModule(); }},
//       };
//   IBMW_PKG_MAIN(ibmw_module_register_array)
// ---------------------------------------------------------------------------
#define IBMW_PKG_MAIN(__ibmw_module_register_array__)                                                                  \
    static constexpr size_t __ibmw_module_register_array_size__ =                                                      \
        sizeof(__ibmw_module_register_array__) / sizeof(__ibmw_module_register_array__[0]);                            \
                                                                                                                       \
    /* Static cache of created module instances, keyed by module name. Used by */                                      \
    /* __IbmwPkgSetDriverSlot to dispatch driver pointers without re-running   */                                      \
    /* the factory. Lives for the lifetime of the dynamic library.             */                                      \
    static std::unordered_map<std::string, ibmw::Module*>& __ibmw_pkg_module_instances__()                             \
    {                                                                                                                  \
        static std::unordered_map<std::string, ibmw::Module*> instances;                                               \
        return instances;                                                                                              \
    }                                                                                                                  \
                                                                                                                       \
    /* Guards the instance cache: the host may create/destroy modules from several threads. */                         \
    static std::mutex& __ibmw_pkg_module_instances_mutex__()                                                           \
    {                                                                                                                  \
        static std::mutex mtx;                                                                                         \
        return mtx;                                                                                                    \
    }                                                                                                                  \
                                                                                                                       \
    static size_t __IbmwPkgGetModuleNum()                                                                              \
    {                                                                                                                  \
        return __ibmw_module_register_array_size__;                                                                    \
    }                                                                                                                  \
                                                                                                                       \
    static const ibmw_string_view_t* __IbmwPkgGetModuleNameList()                                                      \
    {                                                                                                                  \
        static const ibmw_string_view_t* moduleNameList = []() {                                                       \
            static ibmw_string_view_t moduleNameArray[__ibmw_module_register_array_size__];                            \
            for (size_t idx = 0; idx < __ibmw_module_register_array_size__; ++idx) {                                   \
                moduleNameArray[idx] = ibmw::util::ToIbmwStringView(std::get<0>(__ibmw_module_register_array__[idx])); \
            }                                                                                                          \
            return moduleNameArray;                                                                                    \
        }();                                                                                                           \
        return moduleNameList;                                                                                         \
    }                                                                                                                  \
                                                                                                                       \
    static const ibmw_module_base_t* __IbmwPkgCreateModule(ibmw_string_view_t moduleName)                              \
    {                                                                                                                  \
        std::string_view moduleNameStr = ibmw::util::ToStdStringView(moduleName);                                      \
        for (size_t idx = 0; idx < __ibmw_module_register_array_size__; ++idx) {                                       \
            std::string_view curModuleNameStr = std::get<0>(__ibmw_module_register_array__[idx]);                      \
            if (moduleNameStr == curModuleNameStr) {                                                                   \
                /* extern "C" boundary: a throwing factory must not unwind into the host. */                           \
                ibmw::Module* modulePtr = nullptr;                                                                     \
                try {                                                                                                  \
                    modulePtr = (std::get<1>(__ibmw_module_register_array__[idx]))();                                  \
                } catch (...) {                                                                                        \
                    return nullptr;                                                                                    \
                }                                                                                                      \
                if (modulePtr == nullptr)                                                                              \
                    return nullptr;                                                                                    \
                try {                                                                                                  \
                    std::lock_guard<std::mutex> lck(__ibmw_pkg_module_instances_mutex__());                            \
                    __ibmw_pkg_module_instances__()[std::string(moduleNameStr)] = modulePtr;                           \
                } catch (...) {                                                                                        \
                    delete modulePtr;                                                                                  \
                    return nullptr;                                                                                    \
                }                                                                                                      \
                return modulePtr->NativeHandle();                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        return nullptr;                                                                                                \
    }                                                                                                                  \
                                                                                                                       \
    static void __IbmwPkgDestroyModule(const ibmw_module_base_t* modulePtr)                                            \
    {                                                                                                                  \
        if (modulePtr == nullptr)                                                                                      \
            return;                                                                                                    \
        auto* mod = static_cast<ibmw::Module*>(modulePtr->ctx);                                                        \
        {                                                                                                              \
            /* Drop from instance cache before delete; SetDriverSlot post-shutdown becomes safe-no-op. */              \
            std::lock_guard<std::mutex> lck(__ibmw_pkg_module_instances_mutex__());                                    \
            for (auto it = __ibmw_pkg_module_instances__().begin(); it != __ibmw_pkg_module_instances__().end();       \
                 ++it) {                                                                                               \
                if (it->second == mod) {                                                                               \
                    __ibmw_pkg_module_instances__().erase(it);                                                         \
                    break;                                                                                             \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        delete mod;                                                                                                    \
    }                                                                                                                  \
                                                                                                                       \
    /* Typed-slot dispatch: forwards each (slotId, driverPtr) pair to the      */                                      \
    /* matching module instance's SetDriverSlot override. Modules opt in via   */                                      \
    /* IBMW_USE_DRIVER / IBMW_USE_DRIVERS in cpp/module_base.h.                */                                      \
    static void __IbmwPkgSetDriverSlot(ibmw_string_view_t moduleName, ibmw_driver_slot_t slotId, void* driverPtr)      \
    {                                                                                                                  \
        std::string_view moduleNameStr = ibmw::util::ToStdStringView(moduleName);                                      \
        for (size_t idx = 0; idx < __ibmw_module_register_array_size__; ++idx) {                                       \
            std::string_view curModuleNameStr = std::get<0>(__ibmw_module_register_array__[idx]);                      \
            if (moduleNameStr == curModuleNameStr) {                                                                   \
                /* Look up under the lock, call outside it: the user override may     */                               \
                /* create/destroy modules. The host serializes this with destroy.     */                               \
                try {                                                                                                  \
                    ibmw::Module* modulePtr = nullptr;                                                                 \
                    {                                                                                                  \
                        std::lock_guard<std::mutex> lck(__ibmw_pkg_module_instances_mutex__());                        \
                        auto cacheItr = __ibmw_pkg_module_instances__().find(std::string(moduleNameStr));              \
                        if (cacheItr != __ibmw_pkg_module_instances__().end())                                         \
                            modulePtr = cacheItr->second;                                                              \
                    }                                                                                                  \
                    if (modulePtr)                                                                                     \
                        modulePtr->SetDriverSlot(slotId, driverPtr);                                                   \
                } catch (...) {                                                                                        \
                }                                                                                                      \
                return;                                                                                                \
            }                                                                                                          \
        }                                                                                                              \
    }                                                                                                                  \
                                                                                                                       \
    extern "C" {                                                                                                       \
    IBMW_PKG_EXPORT ibmw_pkg_entry_v2_t IbmwPkgEntryV2()                                                               \
    {                                                                                                                  \
        return ibmw_pkg_entry_v2_t{.abi_version = IBMW_PKG_ABI_VERSION_V2,                                             \
                                   .struct_size = sizeof(ibmw_pkg_entry_v2_t),                                         \
                                   .get_module_num = __IbmwPkgGetModuleNum,                                            \
                                   .get_module_name_list = __IbmwPkgGetModuleNameList,                                 \
                                   .create_module = __IbmwPkgCreateModule,                                             \
                                   .destroy_module = __IbmwPkgDestroyModule,                                           \
                                   .set_driver_slot = __IbmwPkgSetDriverSlot};                                         \
    }                                                                                                                  \
    }
