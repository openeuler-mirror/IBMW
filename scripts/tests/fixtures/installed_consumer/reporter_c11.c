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

#include <extension_api/ibmw_reporter_v1.h>

#include <stddef.h>

_Static_assert(IBMW_REPORTER_ABI_VERSION_V1 == 1, "reporter version changed");
_Static_assert(sizeof(ibmw_reporter_v1) == 104, "reporter size changed");
_Static_assert(offsetof(ibmw_reporter_v1, owner) == 8, "owner offset changed");
_Static_assert(offsetof(ibmw_reporter_v1, add_signed) == 96, "add_signed offset changed");

int main(void)
{
    return 0;
}
