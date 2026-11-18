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

#include "managed/play_smoke_subscriber_module.h"
#include "pkg/pkg_macro.h"

using Module =
    ibmw::examples::cpp::play_smoke_test::PlaySmokeSubscriberModule;

static std::tuple<std::string_view, std::function<ibmw::Module*()>>
    ibmw_module_register_array[]{
        {"PlaySmokeCdrSubscriberModule",
         []() -> ibmw::Module* {
           return new Module("PlaySmokeCdrSubscriberModule", "cdr");
         }},
        {"PlaySmokeJsonSubscriberModule",
         []() -> ibmw::Module* {
           return new Module("PlaySmokeJsonSubscriberModule", "json");
         }},
        {"PlaySmokeRos2SubscriberModule",
         []() -> ibmw::Module* {
           return new Module("PlaySmokeRos2SubscriberModule", "ros2");
         }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
