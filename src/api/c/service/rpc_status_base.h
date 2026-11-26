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

#ifdef __cplusplus
extern "C" {
#endif

/// RPC status code definition
typedef enum {
    IBMW_RPC_STATUS_OK = 0,
    IBMW_RPC_STATUS_UNKNOWN = 1,
    IBMW_RPC_STATUS_TIMEOUT = 2,

    // svr side
    IBMW_RPC_STATUS_SVR_UNKNOWN = 1000,
    IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR = 1001,
    IBMW_RPC_STATUS_SVR_NOT_IMPLEMENTED = 1002,
    IBMW_RPC_STATUS_SVR_NOT_FOUND = 1003,
    IBMW_RPC_STATUS_SVR_INVALID_SERIALIZATION_TYPE = 1004,
    IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED = 1005,
    IBMW_RPC_STATUS_SVR_INVALID_DESERIALIZATION_TYPE = 1006,
    IBMW_RPC_STATUS_SVR_DESERIALIZATION_FAILED = 1007,
    IBMW_RPC_STATUS_SVR_HANDLE_FAILED = 1008,
    IBMW_RPC_STATUS_SVR_NOT_READY = 1009,

    // cli side
    IBMW_RPC_STATUS_CLI_UNKNOWN = 2000,
    IBMW_RPC_STATUS_CLI_FUNC_NOT_REGISTERED = 2001,
    IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR = 2002,
    IBMW_RPC_STATUS_CLI_INVALID_CONTEXT = 2003,
    IBMW_RPC_STATUS_CLI_INVALID_ADDR = 2004,
    IBMW_RPC_STATUS_CLI_INVALID_SERIALIZATION_TYPE = 2005,
    IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED = 2006,
    IBMW_RPC_STATUS_CLI_INVALID_DESERIALIZATION_TYPE = 2007,
    IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED = 2008,
    IBMW_RPC_STATUS_CLI_NO_DRIVER_TO_HANDLE = 2009,
    IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED = 2010,
    IBMW_RPC_STATUS_CLI_NOT_READY = 2011,
} ibmw_rpc_status_code_t;

#ifdef __cplusplus
}
#endif
