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
#include <string_view>
#include <utility>

namespace ibmw::runtime::core::transport {
struct TransportInfo;
}

namespace ibmw::extensions::iceoryx_extension {

namespace internal {
template <typename Prepare, typename Rollback>
bool PreparePublisherRegistration(bool created, Prepare&& prepare, Rollback&& rollback) noexcept
{
    if (std::forward<Prepare>(prepare)()) {
        return true;
    }
    if (created) {
        std::forward<Rollback>(rollback)();
    }
    return false;
}
} // namespace internal

class IceoryxTransportDriver;
class IoxPublisher;
class IoxSubscriptionState;
struct IoxSubscriberRegistrationOptions;

void* CreateDriverReporterState() noexcept;
void DestroyDriverReporterState(void*) noexcept;
bool DriverReporterActive(const void*) noexcept;
bool PreparePublisherReporter(void*, IoxPublisher*, const runtime::core::transport::TransportInfo&,
                              bool created) noexcept;
bool PrepareSubscriptionReporter(void*, IoxSubscriberRegistrationOptions&, std::string_view, std::string_view) noexcept;
bool CommitSubscriptionReporter(IoxSubscriptionState*) noexcept;
void ResetSubscriptionReporter(IoxSubscriptionState*) noexcept;
void DestroySubscriptionReporter(IoxSubscriptionState*) noexcept;
void DestroyPublisherReporter(IoxPublisher*) noexcept;

} // namespace ibmw::extensions::iceoryx_extension
