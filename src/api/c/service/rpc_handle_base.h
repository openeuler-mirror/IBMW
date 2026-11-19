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

#include <stddef.h>

#include <stdbool.h>

#include "c/service/rpc_context_base.h"
#include "c/util/function_base.h"
#include "c/util/string.h"
#include "c/util/type_support_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Operate struct for service callback
 * @note
 * Signature: void(*)(uint32_t status)
 * Input 1: RPC result status
 */
typedef struct {
    void (*invoker)(void* object, uint32_t status);
    void (*relocator)(void* from, void* to);
    void (*destroyer)(void* object);
} ibmw_function_service_result_ops_t;

/// Operate struct for service service callback
typedef ibmw_function_service_result_ops_t ibmw_function_service_callback_ops_t;

/// Operate struct for service client callback
typedef ibmw_function_service_result_ops_t ibmw_function_client_callback_ops_t;

/**
 * @brief Operate struct for service service
 * @note
 * Signature:
 * void (*)(
 *     const ibmw_service_context_base_t* ctx_ptr,
 *     const void* req,
 *     void* rsp,
 *     ibmw_function_base_t* callback)
 * Input 1: Rpc server context
 * Input 2: Const pointer to req
 * Input 3: Pointer to rsp
 * Input 4: Rpc result callback, which ops type is 'ibmw_function_service_callback_ops_t'
 */
typedef struct {
    void (*invoker)(void* object, const ibmw_service_context_base_t* ctx_ptr, const void* req, void* rsp,
                    ibmw_function_base_t* callback);
    void (*relocator)(void* from, void* to);
    void (*destroyer)(void* object);
} ibmw_function_service_func_ops_t;

/**
 * @brief RPC handle interface
 *
 */
typedef struct {
    /**
     * @brief Size of this table in bytes (sizeof of the provider's struct).
     * Must be the first field. Consumers reject a table smaller than the
     * struct they were compiled against.
     */
    size_t struct_size;

    /**
     * @brief Function to register rpc service function
     * @note
     * Input 1: Implement pointer to service handle
     * Input 2: Func name
     * Input 3: Custom type support
     * Input 4: Req type support
     * Input 5: Rsp type support
     * Input 6: Service_func
     * Output: Registration result
     */
    bool (*register_service_func)(void* ctx, ibmw_string_view_t func_name, const void* custom_type_support_ptr,
                                  const ibmw_type_support_base_t* req_type_support,
                                  const ibmw_type_support_base_t* rsp_type_support, ibmw_function_base_t* service_func);

    /**
     * @brief Function to register rpc client function
     * @note
     * Input 1: Implement pointer to service handle
     * Input 2: Func name
     * Input 3: Custom type support
     * Input 4: Req type support
     * Input 5: Rsp type support
     * Output: Registration result
     */
    bool (*register_client_func)(void* ctx, ibmw_string_view_t func_name, const void* custom_type_support_ptr,
                                 const ibmw_type_support_base_t* req_type_support,
                                 const ibmw_type_support_base_t* rsp_type_support);

    /**
     * @brief Function to invoke rpc
     * @note
     * Input 1: Implement pointer to service handle
     * Input 2: func name
     * Input 3: Rpc client context
     * Input 4: Const pointer to req
     * Input 5: Pointer to rsp
     * Input 6: Rpc Invoke callback, which ops type is 'ibmw_function_client_callback_ops_t'
     */
    void (*call)(void* ctx, ibmw_string_view_t func_name, const ibmw_service_context_base_t* ctx_ptr,
                 const void* req_ptr, void* rsp_ptr, ibmw_function_base_t* callback);

    /**
     * @brief Function to merge server context to client context
     * @note
     * Input 1: Implement pointer to service handle
     * Input 2: Rpc server context
     * Input 3: Rpc client context, for output
     */
    void (*merge_server_context_to_client_context)(void* ctx, const ibmw_service_context_base_t* server_ctx_ptr,
                                                   const ibmw_service_context_base_t* client_ctx_ptr);

    /// Implement pointer
    void* ctx;
} ibmw_service_handle_base_t;

#ifdef __cplusplus
}
#endif
