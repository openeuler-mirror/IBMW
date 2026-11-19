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

#include "multi_driver_module/multi_driver_module.h"

namespace ibmw::examples::cpp::multi_driver_demo {

bool MultiDriverModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("MultiDriverModule::Setup succeeded.");
    return true;
    // IBMW_PUBSUB_BARE_BODY_END
}

bool MultiDriverModule::Run()
{
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("MultiDriverModule::Run succeeded.");
    return true;
    // IBMW_PUBSUB_BARE_BODY_END
}

void MultiDriverModule::Stop()
{
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("MultiDriverModule::Stop succeeded.");
    // IBMW_PUBSUB_BARE_BODY_END
}

} // namespace ibmw::examples::cpp::multi_driver_demo
