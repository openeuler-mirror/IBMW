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

#include "base/ibmw_config.h"

// This needs to be updated when the code generator is updated
// and backward compatibility is broken.
#define IBMW_MIN_GENCODE_VERSION "0.1.0"

constexpr uint32_t VersionToInt(const char* version)
{
    constexpr uint32_t decimalBase = 10;
    constexpr uint32_t majorScale = 1000000;
    constexpr uint32_t minorScale = 1000;
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;
    const char* p = version;

    while (*p >= '0' && *p <= '9') {
        major = major * decimalBase + (*p - '0');
        ++p;
    }
    if (*p != '.') {
        throw "Invalid version format";
    }
    ++p;

    while (*p >= '0' && *p <= '9') {
        minor = minor * decimalBase + (*p - '0');
        ++p;
    }
    if (*p != '.') {
        throw "Invalid version format";
    }
    ++p;

    while (*p >= '0' && *p <= '9') {
        patch = patch * decimalBase + (*p - '0');
        ++p;
    }

    return (major * majorScale) + (minor * minorScale) + patch;
}

constexpr uint32_t IBMW_RUNTIME_VERSION_INT = VersionToInt(IBMW_RUNTIME_VERSION);
constexpr uint32_t IBMW_MIN_GENCODE_VERSION_INT = VersionToInt(IBMW_MIN_GENCODE_VERSION);
