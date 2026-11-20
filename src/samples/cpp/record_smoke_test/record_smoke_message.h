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
#include <string>

#include "nlohmann/json.hpp"

namespace ibmw::examples::cpp::record_smoke_test {

struct JsonSmokeMessage {
    static constexpr const char* kTypeName = "ibmw.record_smoke.JsonSmokeMessage";
    static constexpr const char* kJsonSchema = R"({
    "$schema":"https://json-schema.org/draft/2020-12/schema",
    "type":"object",
    "required":["sequence", "payload"],
    "properties":{
      "sequence":{"type":"integer", "minimum":0},
      "payload":{"type":"string"}
    }
  })";

    uint64_t sequence = 0;
    std::string payload;
};

inline void to_json(nlohmann::json& value, const JsonSmokeMessage& message)
{
    value = nlohmann::json{{"sequence", message.sequence}, {"payload", message.payload}};
}

inline void from_json(const nlohmann::json& value, JsonSmokeMessage& message)
{
    value.at("sequence").get_to(message.sequence);
    value.at("payload").get_to(message.payload);
}

} // namespace ibmw::examples::cpp::record_smoke_test
