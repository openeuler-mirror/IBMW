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

#include "engine/extension/extension_base.h"
#include "engine/engine.h"
#include "iceoryx_ext/iceoryx_bus.h"

namespace ibmw::extensions::iceoryx_extension {

class IceoryxExtension : public ExtensionBase {
public:
    struct Options {
        uint64_t shm_init_size = 1024;
        std::string runtime_id;
    };

public:
    IceoryxExtension();
    ~IceoryxExtension() override = default;

    std::string_view Name() const noexcept override { return "iceoryx_extension"; }

    bool OnInit(runtime::core::Engine* core_ptr) override;
    void OnShutdown() override;

private:
    void RegisterIceoryxTransportDriver();

private:
    Options options_;

    std::atomic_bool stop_flag_ = false;

    IceoryxBus iceoryx_bus_;
};
} // namespace ibmw::extensions::iceoryx_extension
