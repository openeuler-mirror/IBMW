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

// JSON Pub/Sub demo — Publisher module.
// Publishes SensorReading using JSON type support (no IDL required).

#pragma once

#include <atomic>
#include <optional>

#include "cpp/module_base.h"
#include "cpp/util/json_transport.h"
#include "json_custom_types.h"

namespace my_project {

class JsonPublisherModule : public ibmw::Module {
public:
    JsonPublisherModule() = default;
    ~JsonPublisherModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "JsonPublisherModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    void PublishLoop();
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;
    // SenderAccess<T> bundles publisher + type info into one object.
    std::optional<ibmw::transport::SenderAccess<SensorReading>> access_;
    uint32_t msg_count_ = 0;
    std::atomic<bool> running_{false};
};

} // namespace my_project
