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

#include "extension_api/ibmw_runtime_graph.h"
#include "nlohmann/json.hpp"

namespace ibmw::runtime::core::runtime_graph {

using ibmw::extension::TopicAdvertisement;
using ibmw::extension::TransportCaptureCapability;

nlohmann::json TopicAdvertisementToJson(
    const TopicAdvertisement& advertisement);
TopicAdvertisement TopicAdvertisementFromJson(const nlohmann::json& value);

}  // namespace ibmw::runtime::core::runtime_graph
