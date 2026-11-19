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

#include <list>
#include <string>
#include <string_view>

namespace ibmw {

namespace extension {
class RuntimeV2;
}

namespace runtime::core {
class Engine;
}

class EngineExtensionBase {
public:
    EngineExtensionBase() = default;
    virtual ~EngineExtensionBase() = default;

    EngineExtensionBase(const EngineExtensionBase&) = delete;
    EngineExtensionBase& operator=(const EngineExtensionBase&) = delete;

    virtual std::string_view Name() const noexcept = 0;

    virtual bool Initialize(runtime::core::Engine* core_ptr) noexcept = 0;
    virtual void Shutdown() noexcept = 0;

    // New extensions can opt into the narrow extension-facing runtime contract.
    // Legacy extensions continue to receive Engine until migrated.
    virtual uint32_t RequiredRuntimeAbi() const noexcept { return 0; }
    virtual bool InitializeRuntime(extension::RuntimeV2*) noexcept { return false; }

    virtual std::list<std::pair<std::string, std::string>> GenInitializationReport() const { return {}; }
};

} // namespace ibmw
