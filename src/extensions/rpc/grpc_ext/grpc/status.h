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

#include <cstdint>
#include <string_view>

#include "c/service/rpc_status_base.h"

namespace ibmw::extensions::grpc_extension::grpc {

// Status mapping for failed calls, see https://grpc.io/docs/guides/status-codes/.

// The "grpc-status" a server sends for a failed ibmw rpc status.
const char* ToGrpcStatus(uint32_t code) noexcept;

// The ibmw rpc status a client reports for a non-zero "grpc-status". Lossy:
// several server statuses share one gRPC code (e.g. a serialization failure
// comes back as SVR_DRIVER_INTERNAL_ERROR).
uint32_t FromGrpcStatus(std::string_view grpcStatus) noexcept;

} // namespace ibmw::extensions::grpc_extension::grpc
