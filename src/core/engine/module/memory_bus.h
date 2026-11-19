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

#include "engine/isubsystem.h"
#include "engine/module/allocator_access.h"
#include "engine/core_types.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core::allocator {

class MemoryBus : public ISubsystem {
public:
    struct Options {};

public:
    MemoryBus() = default;
    ~MemoryBus() override = default;

    MemoryBus(const MemoryBus&) = delete;
    MemoryBus& operator=(const MemoryBus&) = delete;

    void Initialize(YAML::Node options_node) override;
    void Start() override;
    void Shutdown() override;

    const AllocatorAccess& GetAllocatorAccess(const util::ModuleDetailInfo& module_info);
    const AllocatorAccess& GetAllocatorAccess(std::string_view module_name = "core")
    {
        return GetAllocatorAccess(util::ModuleDetailInfo{.module_name = std::string(module_name), .pkg_path = "core"});
    }

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const override;

private:
    Options options_;

    AllocatorAccess allocator_access_;
};

} // namespace ibmw::runtime::core::allocator
