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

#include "point_shm_loaned_subscriber_module/point_shm_loaned_subscriber.h"

// Include the transport-specific typesupport translation unit.
// This carries every dds/iceoryx-specific symbol referenced below
// (subscriber handle binding, attach callback, default OnMessage body).
#include "point_shm_loaned_subscriber_module/point_shm_loaned_subscriber_typesupport.inc.cpp"

namespace ibmw::examples::loaned_message_demo_shm_gen {

bool PointShmLoanedSubscriber::Setup(ibmw::Runtime core)
{
    core_ = core;

    // Transport-specific (typesupport inc.cpp): GetSubscriber +
    // OnMessage<T> / LoanedSubscriber<T>::AttachBytes registration that
    // forwards to the user OnMessage virtual after incrementing received_.
    if (!AttachSubscriber()) {
        return false;
    }

    MW_INFO("PointShmLoanedSubscriber::Setup succeeded.");
    return true;
}

bool PointShmLoanedSubscriber::Run()
{
    // Nothing to do — deliveries already flow through the callback
    // installed in Setup(). No driver pointer needed.
    MW_INFO("PointShmLoanedSubscriber::Run started.");
    return true;
}

void PointShmLoanedSubscriber::Stop()
{
    MW_INFO("PointShmLoanedSubscriber::Stop succeeded (received={}, dropped={}).", received_.load(), dropped_.load());
}

// The default OnMessage implementation body is injected by the plugin
// via the transport-specific inc.cpp included above (it carries the
// `on_message_body` user-code marker).

} // namespace ibmw::examples::loaned_message_demo_shm_gen
