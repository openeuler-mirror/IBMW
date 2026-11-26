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

#include <atomic>
#include <optional>
#include <thread>

#include "cpp/module_base.h"

// Transport-specific typesupport lives in the generated inc.h.
// The user-facing template remains transport-agnostic.
#include "normal_publisher_module_typesupport.inc.h"

namespace ros2_chn_demo {

class NormalPublisherModule : public ibmw::Module {
public:
    NormalPublisherModule() = default;
    ~NormalPublisherModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "NormalPublisherModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    void PublishLoop();
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;
    // IBMW_TS_SENDER_ACCESS_MEMBER is defined by the generated inc.h to
    // the transport-specific SenderAccess<T> specialization. User code
    // only ever refers to `access_` through the plugin-provided publish
    // statement.
    IBMW_TS_SENDER_ACCESS_MEMBER access_;
    uint32_t msg_count_ = 0;
    std::atomic<bool> running_{false};
    std::thread publish_thread_;
};

} // namespace ros2_chn_demo
