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

#include <memory>
#include "call_options.h"
#include "cpp/util/type_support.h"
#include "extension_api/type_support_package_loader.h"

namespace ibmw::cli::service {
// Internal optional adapter. It is not a public Package or TypeSupport ABI.
struct NativeCallTypes {
    virtual ~NativeCallTypes() = default;
    ibmw::util::TypeSupportRef request;
    ibmw::util::TypeSupportRef response;
    const void* service = nullptr;
};
struct CallTypes {
    std::vector<std::unique_ptr<ibmw::extension::TypeSupportPackageLoader>> packages;
    std::shared_ptr<void> native_library;
    std::unique_ptr<NativeCallTypes> native_types;
    ibmw::util::TypeSupportRef request;
    ibmw::util::TypeSupportRef response;
    const void* custom_service = nullptr;
    std::string function;
    std::string serialization;
};
CallTypes LoadCallTypes(const CallOptions& options);
std::string ParseCallRequest(std::string_view text);
} // namespace ibmw::cli::service
