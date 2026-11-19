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

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/runtime_graph/runtime_registration.h"

namespace ibmw::runtime::core::runtime_graph {

class TopicGraph {
public:
    void Clear();
    void MergeRuntime(const RuntimeRegistration& runtime);
    void ReplaceRuntimes(const std::vector<RuntimeRegistration>& runtimes);

    std::vector<TopicAdvertisement> Find(std::string_view topic_name) const;
    std::vector<std::string> Topics() const;

private:
    std::unordered_map<std::string, std::vector<TopicAdvertisement>> topics_;
};

} // namespace ibmw::runtime::core::runtime_graph
