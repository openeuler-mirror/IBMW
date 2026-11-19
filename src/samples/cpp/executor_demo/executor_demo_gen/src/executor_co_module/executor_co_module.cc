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

#include "executor_co_module/executor_co_module.h"

namespace executor_demo {

bool ExecutorCoModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("ExecutorCoModule::Setup succeeded.");
    return true;
    // IBMW_PUBSUB_BARE_BODY_END
}

bool ExecutorCoModule::Run()
{
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("ExecutorCoModule::Run succeeded.");
    return true;
    // IBMW_PUBSUB_BARE_BODY_END
}

void ExecutorCoModule::Stop()
{
    // IBMW_PUBSUB_BARE_BODY_BEGIN
    MW_INFO("ExecutorCoModule::Stop succeeded.");
    // IBMW_PUBSUB_BARE_BODY_END
}

} // namespace executor_demo
