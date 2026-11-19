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

#include "engine/extension/extension_base.h"

#include "engine/engine.h"

namespace ibmw {

bool ExtensionBase::Initialize(runtime::core::Engine* core_ptr) noexcept
{
    try {
        core_ptr_ = core_ptr;

        // Auto-register logger lifecycle hooks.
        // After log subsystem init: bind the real logger.
        core_ptr_->RegisterHook(
            runtime::core::After(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kLogger), [this] {
                if (extension_logger_) {
                    extension_logger_->Set(
                        ibmw::logger::LoggerRef(core_ptr_->GetLoggingSubsystem().GetLoggerAccess().NativeHandle()));
                }
            });

        // Keep the real logger while dependent subsystems shut down, then revert
        // immediately before the logging subsystem itself is destroyed.
        core_ptr_->RegisterHook(
            runtime::core::Before(runtime::core::Phase::kStopping, runtime::core::Subsystem::kLogger), [this] {
                if (extension_logger_) {
                    extension_logger_->Set(ibmw::logger::LoggerRef{});
                }
            });

        // Delegate to subclass.
        bool ok = OnInit(core_ptr);
        init_ok_ = ok;
        return ok;
    } catch (const std::exception& e) {
        // Use simple logger since the real logger may not be available yet.
        auto lgr = Logger();
        MW_LOG(lgr, ibmw::common::util::kLogLevelError, "Extension '{}' Initialize failed: {}", Name(), e.what());
        return false;
    }
}

void ExtensionBase::Shutdown() noexcept
{
    try {
        if (!init_ok_) {
            return;
        }
        OnShutdown();
    } catch (const std::exception& e) {
        auto lgr = Logger();
        MW_LOG(lgr, ibmw::common::util::kLogLevelError, "Extension '{}' Shutdown failed: {}", Name(), e.what());
    }
}

} // namespace ibmw
