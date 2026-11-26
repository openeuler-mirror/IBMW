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

#include "cpp/module_base.h"

// Transport-specific typesupport lives in the generated inc.h.
// The user-facing template remains transport-agnostic.
#include "normal_subscriber_module_typesupport.inc.h"

namespace ros2_chn_demo {

class NormalSubscriberModule : public ibmw::Module {
public:
    NormalSubscriberModule() = default;
    ~NormalSubscriberModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "NormalSubscriberModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;
};

} // namespace ros2_chn_demo
