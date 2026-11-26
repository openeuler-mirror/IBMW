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

#include "c/util/function_base.h"
#include "c/util/string.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Operate struct for parameter value release callback
 * @note Signature: void(*)()
 *
 */
typedef struct {
    void (*invoker)(void* object);
    void (*relocator)(void* from, void* to);
    void (*destroyer)(void* object);
} ibmw_function_parameter_val_release_callback_ops_t;

/// Parameter value with release callback
typedef struct {
    /// parameter value
    ibmw_string_view_t parameter_val;

    /**
     * @brief release callback
     * @note ops type is ibmw_function_parameter_val_release_callback_ops_t
     */
    ibmw_function_base_t* release_callback;
} ibmw_parameter_val_view_holder_t;

/// Parameter handle
typedef struct {
    /**
     * @brief Size of this table in bytes (sizeof of the provider's struct).
     * Must be the first field. Consumers reject a table smaller than the
     * struct they were compiled against.
     */
    size_t struct_size;

    /**
     * @brief Get parameter reference
     * @note
     * Input 1: Implement pointer to parameter handle
     * Input 2: Parameter key
     * Output: Parameter value with release callback
     */
    ibmw_parameter_val_view_holder_t (*get_parameter)(void* ctx, ibmw_string_view_t key);

    /**
     * @brief Set parameter
     * @note
     * Input 1: Implement pointer to parameter handle
     * Input 2: Parameter key
     * Input 3: Parameter value
     */
    void (*set_parameter)(void* ctx, ibmw_string_view_t key, ibmw_string_view_t val);

    /// Implement pointer
    void* ctx;
} ibmw_parameter_handle_base_t;

#ifdef __cplusplus
}
#endif
