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

// JSON custom message types for pub/sub and RPC demos.
// No IDL or code generation required — just plain C++ structs
// with nlohmann::json serialization support.
//
// Uses NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT to auto-generate
// to_json / from_json — each field is listed only ONCE.

#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace my_project {

// ---------------------------------------------------------------------------
// Pub/Sub message: SensorReading
// ---------------------------------------------------------------------------

struct SensorReading {
    static constexpr const char* kTypeName = "my_project.SensorReading";

    std::string sensor_id;
    double temperature = 0.0;
    double humidity = 0.0;
    uint64_t timestamp_ms = 0;
    std::vector<double> extra_values;

    // Auto-generates to_json / from_json — fields listed once only.
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(SensorReading, sensor_id, temperature, humidity, timestamp_ms,
                                                extra_values)
};

// ---------------------------------------------------------------------------
// RPC request / response types: ComputeRequest, ComputeResponse
// ---------------------------------------------------------------------------

struct ComputeRequest {
    static constexpr const char* kTypeName = "my_project.ComputeRequest";

    std::string operation; // e.g. "add", "multiply"
    double operand_a = 0.0;
    double operand_b = 0.0;

    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ComputeRequest, operation, operand_a, operand_b)
};

struct ComputeResponse {
    static constexpr const char* kTypeName = "my_project.ComputeResponse";

    uint32_t code = 0;
    std::string msg;
    double result = 0.0;

    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ComputeResponse, code, msg, result)
};

} // namespace my_project
