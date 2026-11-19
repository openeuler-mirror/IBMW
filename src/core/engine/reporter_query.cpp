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

#include "extension_api/ibmw_reporter_v1.h"

#ifdef IBMW_ENABLE_REPORTER_V1
extern "C" const ibmw_reporter_v1* ibmw_reporter_query_enabled_v1(void);
extern "C" const ibmw_reporter_batch_v1* ibmw_reporter_query_batch_enabled_v1(void);
#endif

extern "C" IBMW_REPORTER_EXPORT const ibmw_reporter_v1* ibmw_reporter_query_v1(void)
{
#ifdef IBMW_ENABLE_REPORTER_V1
    return ibmw_reporter_query_enabled_v1();
#else
    return nullptr;
#endif
}

extern "C" IBMW_REPORTER_EXPORT const ibmw_reporter_batch_v1* ibmw_reporter_query_batch_v1(void)
{
#ifdef IBMW_ENABLE_REPORTER_V1
    return ibmw_reporter_query_batch_enabled_v1();
#else
    return nullptr;
#endif
}
