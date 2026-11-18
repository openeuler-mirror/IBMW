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

namespace ibmw::examples::cpp::play_smoke_test {

struct JsonHeader {
  uint64_t time_stamp = 0;
  std::string frame_id;
  uint64_t sequence_num = 0;
};

inline void to_json(nlohmann::json& value, const JsonHeader& message) {
  value = nlohmann::json{{"time_stamp", message.time_stamp},
                         {"frame_id", message.frame_id},
                         {"sequence_num", message.sequence_num}};
}

inline void from_json(const nlohmann::json& value, JsonHeader& message) {
  value.at("time_stamp").get_to(message.time_stamp);
  value.at("frame_id").get_to(message.frame_id);
  value.at("sequence_num").get_to(message.sequence_num);
}

}  // namespace ibmw::examples::cpp::play_smoke_test
