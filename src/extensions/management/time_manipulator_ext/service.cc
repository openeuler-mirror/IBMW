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

#include "time_manipulator_ext/service.h"
#include "time_manipulator_ext/global.h"

namespace ibmw::extensions::time_manipulator_extension {

void TimeManipulatorServiceImpl::HandleSetTimeRatio(
    const ibmw::protocols::time_manipulator_extension::SetTimeRatioReq& req,
    ibmw::protocols::time_manipulator_extension::CommonRsp& rsp)
{
    auto itr = executor_map_.find(req.executor_name);
    if (itr == executor_map_.end()) [[unlikely]] {
        SetErrorCode(ErrorCode::kInvalidExecutorName, rsp);
        return;
    }

    if (!itr->second->SetTimeRatio(req.time_ratio)) [[unlikely]] {
        SetErrorCode(ErrorCode::kInvalidTimeRatio, rsp);
    }
    rsp.time_ratio = itr->second->GetTimeRatio();
}

void TimeManipulatorServiceImpl::HandlePause(const ibmw::protocols::time_manipulator_extension::PauseReq& req,
                                             ibmw::protocols::time_manipulator_extension::CommonRsp& rsp)
{
    auto itr = executor_map_.find(req.executor_name);
    if (itr == executor_map_.end()) [[unlikely]] {
        SetErrorCode(ErrorCode::kInvalidExecutorName, rsp);
        return;
    }

    itr->second->SetTimeRatio(0.0);
    rsp.time_ratio = itr->second->GetTimeRatio();
}

void TimeManipulatorServiceImpl::HandleGetTimeRatio(
    const ibmw::protocols::time_manipulator_extension::GetTimeRatioReq& req,
    ibmw::protocols::time_manipulator_extension::CommonRsp& rsp)
{
    auto itr = executor_map_.find(req.executor_name);
    if (itr == executor_map_.end()) [[unlikely]] {
        SetErrorCode(ErrorCode::kInvalidExecutorName, rsp);
        return;
    }

    rsp.time_ratio = itr->second->GetTimeRatio();
}

} // namespace ibmw::extensions::time_manipulator_extension
