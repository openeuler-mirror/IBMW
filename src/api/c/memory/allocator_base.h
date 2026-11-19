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

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /**
     * @brief Size of this table in bytes (sizeof of the provider's struct).
     * Must be the first field. Consumers reject a table smaller than the
     * struct they were compiled against.
     */
    size_t struct_size;

    /**
     * @brief Get thread local buf from core
     *
     */
    void* (*get_thread_local_buf)(void* ctx, size_t buf_size);

    /// Implement pointer
    void* ctx;
} ibmw_allocator_base_t;

#ifdef __cplusplus
}
#endif
