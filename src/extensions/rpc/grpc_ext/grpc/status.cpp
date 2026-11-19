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

#include "grpc_ext/grpc/status.h"

namespace ibmw::extensions::grpc_extension::grpc {

const char* ToGrpcStatus(uint32_t code) noexcept
{
    switch (code) {
        case IBMW_RPC_STATUS_TIMEOUT:
            return "4"; // DEADLINE_EXCEEDED
        case IBMW_RPC_STATUS_SVR_NOT_IMPLEMENTED:
        case IBMW_RPC_STATUS_SVR_NOT_FOUND:
            return "12"; // UNIMPLEMENTED
        case IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR:
        case IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED:
            return "13"; // INTERNAL
        case IBMW_RPC_STATUS_SVR_NOT_READY:
            return "14"; // UNAVAILABLE
        default:
            return "2"; // UNKNOWN
    }
}

uint32_t FromGrpcStatus(std::string_view grpcStatus) noexcept
{
    if (grpcStatus == "4") {
        return IBMW_RPC_STATUS_TIMEOUT;
    }
    if (grpcStatus == "12") {
        return IBMW_RPC_STATUS_SVR_NOT_IMPLEMENTED;
    }
    if (grpcStatus == "13") {
        return IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR;
    }
    if (grpcStatus == "14") {
        return IBMW_RPC_STATUS_SVR_NOT_READY;
    }
    return IBMW_RPC_STATUS_CLI_UNKNOWN;
}

} // namespace ibmw::extensions::grpc_extension::grpc
