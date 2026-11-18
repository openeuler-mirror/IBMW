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

IBMW_DECLARE_EXTENSION_LOGGER(ibmw::extensions::shm_extension)

namespace ibmw::extensions::shm_extension {
// Installs the plugin's logger for a host that links the plugin and uses
// ShmTransportDriver without the engine (ibmw_shm_ext_bench_so); the engine
// sets it through the extension's logger hook instead. A function, not the
// exported g_logger object, so the ExtensionLogger layout stays private.
__attribute__((visibility("default"))) void SetShmExtensionLogger(::ibmw::logger::LoggerRef logger);
}  // namespace ibmw::extensions::shm_extension

#undef MW_LOGGER
#define MW_LOGGER ibmw::extensions::shm_extension::g_logger.Get()
#include "base/log_util.h"
