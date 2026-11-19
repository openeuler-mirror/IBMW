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

#include <string>

#include "engine/isubsystem.h"
#include "engine/module/parameter_handle.h"
#include "engine/module/parameter_handle_access.h"
#include "engine/core_types.h"
#include "base/string_util.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core::parameter {

class ParameterStore : public ISubsystem {
public:
    struct Options {};

public:
    ParameterStore() = default;
    ~ParameterStore() override = default;

    ParameterStore(const ParameterStore&) = delete;
    ParameterStore& operator=(const ParameterStore&) = delete;

    void Initialize(YAML::Node options_node) override;
    void Start() override;
    void Shutdown() override;

    const ParameterHandleAccess& GetParamsAccess(const util::ModuleDetailInfo& module_info);
    const ParameterHandleAccess& GetParamsAccess(std::string_view module_name = "core")
    {
        return GetParamsAccess(util::ModuleDetailInfo{.module_name = std::string(module_name), .pkg_path = "core"});
    }

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const override;

    ParameterHandle* GetParams(std::string_view module_name) const;
    std::vector<std::string> ListModules() const;

private:
    Options options_;

    class ParameterHandleAccessWrap {
    public:
        ParameterHandleAccessWrap() : parameter_handle_access(parameter_handle) {}

        ParameterHandle parameter_handle;
        ParameterHandleAccess parameter_handle_access;
    };

    std::unordered_map<std::string, std::unique_ptr<ParameterHandleAccessWrap>, ibmw::common::util::StringHash,
                       std::equal_to<>>
        parameter_handle_access_wrap_map_;
};

} // namespace ibmw::runtime::core::parameter
