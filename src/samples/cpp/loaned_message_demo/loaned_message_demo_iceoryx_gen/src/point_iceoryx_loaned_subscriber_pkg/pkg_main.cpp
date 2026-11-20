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

// Pkg-mode entry point for loaned_sub_iox_app.

#include "pkg/pkg_macro.h"

#include "point_iceoryx_loaned_subscriber_module/point_iceoryx_loaned_subscriber.h"

static ibmw::Module* NewPointIceoryxLoanedSubscriber()
{
    return new ibmw::examples::loaned_message_demo_iceoryx_gen::PointIceoryxLoanedSubscriber();
}

static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"PointIceoryxLoanedSubscriber", NewPointIceoryxLoanedSubscriber}};

IBMW_PKG_MAIN(ibmw_module_register_array)
