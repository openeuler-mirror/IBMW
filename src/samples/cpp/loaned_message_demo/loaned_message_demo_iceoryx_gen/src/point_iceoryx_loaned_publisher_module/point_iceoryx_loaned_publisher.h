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

//
// Loaned Publisher (transport-agnostic). The generated TypeSupport fragment
// binds the stable SenderAccess<T> / LoanedSample<T> API to the message type;
// concrete transport selection remains in runtime configuration.
//
// The user-facing template remains transport-agnostic.

#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>
#include <thread>

#include "cpp/module_base.h"

// Message TypeSupport binding lives in the generated inc.h. It defines the
// IBMW_TS_LOANED_PUB_* macros referenced below using only public APIs.
#include "point_iceoryx_loaned_publisher_typesupport.inc.h"

namespace ibmw::examples::loaned_message_demo_iceoryx_gen {

class PointIceoryxLoanedPublisher : public ibmw::Module {
public:
    PointIceoryxLoanedPublisher() = default;
    ~PointIceoryxLoanedPublisher() override = default;

    // The public loaned API requires an in-place-safe message type.
    IBMW_TS_LOANED_PUB_STATIC_ASSERT;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "PointIceoryxLoanedPublisher"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    // Defined in the typesupport inc.cpp.
    bool SetupPublisher();
    void PrintStatistics();
    void PublishLoop();
    auto GetLogger() { return core_.GetLogger(); }

    ibmw::Runtime core_;

    // Plugin-injected stable publisher access for the selected message type.
    IBMW_TS_LOANED_PUB_MEMBER;

    std::thread publish_thread_;
    std::atomic<bool> running_{false};
    uint64_t publish_count_{0};
    uint64_t zero_copy_count_{0};
    uint64_t fallback_count_{0};
};

} // namespace ibmw::examples::loaned_message_demo_iceoryx_gen
