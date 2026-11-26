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

#include <functional>
#include <memory>
#include <string>

#include "cpp/service/rpc_context.h"
#include "cpp/service/rpc_status.h"
#include "cpp/util/type_support.h"

namespace ibmw::runtime::core::service {

struct ServiceInfo {
    std::string func_name;
    std::string pkg_path;
    std::string module_name;
    uint64_t index = 0;

    const void* custom_type_support_ptr;
    ibmw::util::TypeSupportRef req_type_support_ref;
    ibmw::util::TypeSupportRef rsp_type_support_ref;
};

struct ServiceMessageFrame {
    const ServiceInfo& info;

    const void* req_ptr;
    void* rsp_ptr;

    ibmw::rpc::ContextRef ctx_ref;

    std::function<void(ibmw::rpc::Status)> callback;

    std::unordered_map<std::string, std::shared_ptr<ibmw::util::BufferArrayView>, ibmw::common::util::StringHash,
                       std::equal_to<>>
        req_serialization_cache;
    std::unordered_map<std::string, std::shared_ptr<ibmw::util::BufferArrayView>, ibmw::common::util::StringHash,
                       std::equal_to<>>
        rsp_serialization_cache;
};

} // namespace ibmw::runtime::core::service
