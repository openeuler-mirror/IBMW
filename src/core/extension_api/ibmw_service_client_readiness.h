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
#include <string_view>
namespace ibmw::extension {
// Optional capability, separate from the existing ServiceDriver vtable.
// Readiness is connection state, not an exactly-once delivery guarantee.
class ServiceClientReadinessV1 {
public:
    virtual ~ServiceClientReadinessV1() = default;
    virtual bool IsClientReady(std::string_view module, std::string_view function) const noexcept = 0;
};
} // namespace ibmw::extension
