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

#include "parameter_ext/service.h"

#include <algorithm>
#include "parameter_ext/global.h"

#include <utility>
#include <vector>

namespace ibmw::extensions::parameter_extension {

void ParameterServiceImpl::LogHandlerFailure(const char* what) noexcept
{
    try {
        MW_ERROR_INTERVAL(1000, "Parameter service handler failed: {}", what);
    } catch (...) {
        // This function is noexcept; a failed log line is not reported again.
    }
}

void ParameterServiceImpl::HandleSet(const ibmw::protocols::parameter_extension::SetParameterReq& req,
                                     ibmw::protocols::parameter_extension::SetParameterRsp& rsp)
{
    auto* parameterHandlePtr = parameter_store_ptr_->GetParams(req.module_name);
    if (parameterHandlePtr == nullptr) {
        SetErrorCode(ErrorCode::kInvalidModuleName, rsp);
        return;
    }
    if (req.parameter_key.empty()) {
        SetErrorCode(ErrorCode::kInvalidParameterName, rsp);
        return;
    }
    parameterHandlePtr->SetParameterValue(req.parameter_key, req.parameter_value);
}

void ParameterServiceImpl::HandleGet(const ibmw::protocols::parameter_extension::GetParameterReq& req,
                                     ibmw::protocols::parameter_extension::GetParameterRsp& rsp)
{
    auto* parameterHandlePtr = parameter_store_ptr_->GetParams(req.module_name);
    if (parameterHandlePtr == nullptr) {
        SetErrorCode(ErrorCode::kInvalidModuleName, rsp);
        return;
    }

    if (req.parameter_key.empty()) {
        SetErrorCode(ErrorCode::kInvalidParameterName, rsp);
        return;
    }
    auto parameterPtr = parameterHandlePtr->GetParameter(req.parameter_key);
    if (parameterPtr) {
        rsp.parameter_value = *parameterPtr;
    } else {
        SetErrorCode(ErrorCode::kParameterNotFound, rsp);
    }
}

void ParameterServiceImpl::HandleList(const ibmw::protocols::parameter_extension::ListParameterReq& req,
                                      ibmw::protocols::parameter_extension::ListParameterRsp& rsp)
{
    auto* parameterHandlePtr = parameter_store_ptr_->GetParams(req.module_name);
    if (parameterHandlePtr == nullptr) {
        SetErrorCode(ErrorCode::kInvalidModuleName, rsp);
        return;
    }

    rsp.parameter_keys = parameterHandlePtr->ListParameter();
    std::sort(rsp.parameter_keys.begin(), rsp.parameter_keys.end());
}

void ParameterServiceImpl::HandleDump(const ibmw::protocols::parameter_extension::DumpParameterReq& req,
                                      ibmw::protocols::parameter_extension::DumpParameterRsp& rsp)
{
    for (const auto& moduleName : req.module_names) {
        auto* parameterHandlePtr = parameter_store_ptr_->GetParams(moduleName);

        // Check the legality of module name
        if (parameterHandlePtr == nullptr) {
            rsp.module_parameter_map.clear();
            SetErrorCode(ErrorCode::kInvalidModuleName, rsp);
            return;
        }

        auto& parameterMap = rsp.module_parameter_map[moduleName];

        const auto& parameterNames = parameterHandlePtr->ListParameter();

        for (const auto& parameterName : parameterNames) {
            auto parameterPtr = parameterHandlePtr->GetParameter(parameterName);
            if (!parameterPtr) [[unlikely]] {
                continue;
            }

            parameterMap.value.emplace(parameterName, *parameterPtr);
        }
    }
}

void ParameterServiceImpl::HandleLoad(const ibmw::protocols::parameter_extension::LoadParameterReq& req,
                                      ibmw::protocols::parameter_extension::LoadParameterRsp& rsp)
{
    // Validate the whole request before applying anything, so that a bad
    // module name or key does not leave the parameters half loaded.
    std::vector<std::pair<ibmw::runtime::core::parameter::ParameterHandle*,
                          const decltype(req.module_parameter_map)::mapped_type*>>
        targets;
    targets.reserve(req.module_parameter_map.size());
    for (const auto& [moduleName, parameterMap] : req.module_parameter_map) {
        auto* parameterHandlePtr = parameter_store_ptr_->GetParams(moduleName);

        // Check the legality of module name
        if (parameterHandlePtr == nullptr) {
            SetErrorCode(ErrorCode::kInvalidModuleName, rsp);
            return;
        }
        for (const auto& [key, value] : parameterMap.value) {
            if (key.empty()) {
                SetErrorCode(ErrorCode::kInvalidParameterName, rsp);
                return;
            }
        }
        targets.emplace_back(parameterHandlePtr, &parameterMap);
    }

    for (const auto& [parameterHandlePtr, parameterMap] : targets) {
        for (const auto& [key, value] : parameterMap->value) {
            parameterHandlePtr->SetParameter(key, value);
        }
    }
}

void ParameterServiceImpl::HandleListModules(const ibmw::protocols::parameter_extension::ListModulesReq&,
                                             ibmw::protocols::parameter_extension::ListModulesRsp& rsp)
{
    rsp.module_names = parameter_store_ptr_->ListModules();
}

} // namespace ibmw::extensions::parameter_extension
