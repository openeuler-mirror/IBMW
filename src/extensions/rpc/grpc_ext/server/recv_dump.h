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

#include <cstddef>
#include <cstdint>
#include <string>

namespace ibmw::extensions::grpc_extension::server {

// Trace dump of received bytes (EXT-010): hex on the first line and printable
// characters on the second, limited to the first max_bytes bytes.
std::string FormatRecvDump(const uint8_t* data, size_t size, size_t maxBytes = 64);

} // namespace ibmw::extensions::grpc_extension::server
