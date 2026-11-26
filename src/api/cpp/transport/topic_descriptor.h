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

#include <map>
#include <string>
#include <vector>

#include "cpp/util/schema_support.h"

namespace ibmw::transport {

struct TopicMetaKey {
    std::string topic_name;
    std::string msg_type;

    bool operator==(const TopicMetaKey& rhs) const { return topic_name == rhs.topic_name && msg_type == rhs.msg_type; }

    struct Hash {
        std::size_t operator()(const TopicMetaKey& key) const
        {
            return std::hash<std::string>{}(key.topic_name) ^ std::hash<std::string>{}(key.msg_type);
        }
    };
};

struct QosDescriptor {
    std::map<std::string, std::string> policies;

    bool Empty() const noexcept { return policies.empty(); }
};

struct TopicDescriptor {
    std::string topic;
    std::string msg_type;
    std::string serialization_type;
    ibmw::util::SchemaDescriptor schema;
    QosDescriptor qos;
    std::vector<std::string> available_drivers;
};

} // namespace ibmw::transport
