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

#include "extension_api/extension_logger.h"

IBMW_DECLARE_EXTENSION_LOGGER(ibmw::extensions::dds_extension)

namespace ibmw::extensions::dds_extension {

// Forward declaration
class DdsTransportDriver;

// Global accessor for DDS driver (set by extension during initialization)
__attribute__((visibility("default"))) void SetDdsTransportDriver(DdsTransportDriver* driver);
__attribute__((visibility("default"))) DdsTransportDriver* GetDdsTransportDriver();

}  // namespace ibmw::extensions::dds_extension

#undef MW_LOGGER
#define MW_LOGGER ibmw::extensions::dds_extension::g_logger.Get()
#include "base/log_util.h"
