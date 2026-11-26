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

/**
 * @brief String
 *
 */
typedef struct {
    /// Char buffer
    char* str;

    /// Length of char buffer
    size_t len;
} ibmw_string_t;

/**
 * @brief String array
 *
 */
typedef struct {
    /// String array
    ibmw_string_t* str_array;

    /// Length of string array
    size_t len;
} ibmw_string_array_t;

/**
 * @brief String view
 *
 */
typedef struct {
    /// Const char buffer
    const char* str;

    /// Length of char buffer
    size_t len;
} ibmw_string_view_t;

/**
 * @brief String view array
 *
 */
typedef struct {
    /// String view array
    const ibmw_string_view_t* str_array;

    /// Length of string view array
    size_t len;
} ibmw_string_view_array_t;

#ifdef __cplusplus
}
#endif
