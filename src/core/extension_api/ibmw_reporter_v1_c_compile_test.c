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

#if defined(__cplusplus)
static_assert(offsetof(ibmw_reporter_v1, abi_version) == 0, "ABI");
static_assert(offsetof(ibmw_reporter_v1, owner) == 8, "ABI");
#else
_Static_assert(offsetof(ibmw_reporter_v1, abi_version) == 0, "ABI");
_Static_assert(offsetof(ibmw_reporter_v1, owner) == 8, "ABI");
#endif

int ibmw_reporter_v1_c_header_compile_test(void)
{
    const ibmw_reporter_v1* reporter = ibmw_reporter_query_v1();
    return reporter == 0 ? 0 : (int)reporter->abi_version;
}
