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

#include "dds_ext/global.h"

IBMW_DEFINE_EXTENSION_LOGGER(ibmw::extensions::dds_extension)

namespace ibmw::extensions::dds_extension {

static DdsTransportDriver* global_dds_driver = nullptr;

void SetDdsTransportDriver(DdsTransportDriver* driver)
{
    global_dds_driver = driver;
}
DdsTransportDriver* GetDdsTransportDriver()
{
    return global_dds_driver;
}

} // namespace ibmw::extensions::dds_extension
