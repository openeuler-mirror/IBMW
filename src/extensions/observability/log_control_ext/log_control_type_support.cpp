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

#include "log_control_ext/log_control_type_support.h"
#include "cpp/util/json_type_support.h"
#include <stdexcept>

namespace ibmw::extensions::log_control_extension {
const ibmw_type_support_base_t* FindLogControlTypeSupport(std::string_view name)
{
    using namespace ibmw::protocols::log_control_extension;
    if (name == GetModuleLogLevelReq::kTypeName) {
        return ibmw::json::GetJsonMessageTypeSupport<GetModuleLogLevelReq>();
    }
    if (name == GetModuleLogLevelRsp::kTypeName) {
        return ibmw::json::GetJsonMessageTypeSupport<GetModuleLogLevelRsp>();
    }
    if (name == SetModuleLogLevelReq::kTypeName) {
        return ibmw::json::GetJsonMessageTypeSupport<SetModuleLogLevelReq>();
    }
    if (name == SetModuleLogLevelRsp::kTypeName) {
        return ibmw::json::GetJsonMessageTypeSupport<SetModuleLogLevelRsp>();
    }
    throw std::invalid_argument("Unknown log control protocol type.");
}
} // namespace ibmw::extensions::log_control_extension
