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

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

#include <rosidl_runtime_cpp/traits.hpp>

#include "cpp/util/schema_support.h"

namespace ibmw::ros2 {

using Ros2DefinitionLoader = std::function<std::string(std::string_view)>;

namespace schema_detail {

inline std::string Trim(std::string_view value)
{
    const auto begin = value.find_first_not_of(" \t\r");
    if (begin == std::string_view::npos) {
        return {};
    }
    const auto end = value.find_last_not_of(" \t\r");
    return std::string(value.substr(begin, end - begin + 1));
}

inline bool IsPrimitiveTypeName(std::string_view type)
{
    static constexpr std::string_view kPrimitive[] = {"bool",   "byte",  "char",   "float32", "float64",
                                                      "int8",   "uint8", "int16",  "uint16",  "int32",
                                                      "uint32", "int64", "uint64", "string",  "wstring"};
    for (const auto primitive : kPrimitive) {
        if (type == primitive ||
            (type.starts_with(primitive) && type.size() > primitive.size() && type[primitive.size()] == '<')) {
            return true;
        }
    }
    return false;
}

inline std::string CanonicalRos2TypeName(std::string_view package, std::string_view fieldType)
{
    const auto slash = fieldType.find('/');
    if (slash == std::string_view::npos) {
        return std::string(package) + "/msg/" + std::string(fieldType);
    }
    const auto second = fieldType.find('/', slash + 1);
    if (second == std::string_view::npos) {
        return std::string(fieldType.substr(0, slash)) + "/msg/" + std::string(fieldType.substr(slash + 1));
    }
    return std::string(fieldType);
}

// Pending and visited message types of the breadth-first walk over nested definitions.
struct SchemaWalk {
    std::stringstream schema;
    std::queue<std::string> pending;
    std::unordered_set<std::string> visited;
};

// Writes one declaration line of the definition of `current` and queues a not yet visited nested type.
inline void AppendSchemaLine(SchemaWalk& walk, const std::string& current, const std::string& package, std::string line)
{
    const auto comment = line.find('#');
    if (comment != std::string::npos) {
        line.erase(comment);
    }
    line = Trim(line);
    if (line.empty()) {
        return;
    }

    std::istringstream tokens(line);
    std::string fieldType;
    tokens >> fieldType;
    std::string declaration;
    std::getline(tokens, declaration);
    declaration = Trim(declaration);
    if (fieldType.empty() || declaration.empty()) {
        throw std::runtime_error("Invalid ROS2 message declaration in " + current + ": " + line);
    }

    std::string arraySuffix;
    const auto array = fieldType.find('[');
    if (array != std::string::npos) {
        arraySuffix = fieldType.substr(array);
        fieldType.erase(array);
    }
    if (IsPrimitiveTypeName(fieldType)) {
        walk.schema << fieldType << arraySuffix << ' ' << declaration << '\n';
        return;
    }

    const std::string nested = CanonicalRos2TypeName(package, fieldType);
    walk.schema << nested << arraySuffix << ' ' << declaration << '\n';
    if (walk.visited.insert(nested).second) {
        walk.pending.push(nested);
    }
}

inline std::string CanonicalRos2SchemaFromDefinitions(std::string_view rootType,
                                                      const Ros2DefinitionLoader& loadDefinition)
{
    const std::string root = CanonicalRos2TypeName({}, rootType);
    const auto rootSlash = root.find('/');
    if (rootSlash == std::string::npos || root.front() == '/') {
        throw std::invalid_argument("ROS2 type must include a package");
    }

    SchemaWalk walk;
    walk.pending.push(root);
    walk.visited.insert(root);
    bool first = true;

    while (!walk.pending.empty()) {
        const std::string current = std::move(walk.pending.front());
        walk.pending.pop();
        const std::string definition = loadDefinition(current);
        if (definition.empty()) {
            throw std::runtime_error("ROS2 message definition is empty for " + current);
        }
        if (!first) {
            walk.schema << "================================================================================\n";
            walk.schema << "MSG: " << current << '\n';
        }
        first = false;

        const auto packageEnd = current.find('/');
        const std::string package = current.substr(0, packageEnd);
        std::istringstream lines(definition);
        std::string line;
        while (std::getline(lines, line)) {
            AppendSchemaLine(walk, current, package, line);
        }
    }
    return walk.schema.str();
}

inline std::string ServiceMessageDefinition(const std::filesystem::path& path, bool response)
{
    std::ifstream input(path);
    if (!input) {
        return {};
    }
    std::stringstream selected;
    std::string line;
    bool inResponse = false;
    while (std::getline(input, line)) {
        if (Trim(line) == "---") {
            inResponse = true;
            continue;
        }
        if (inResponse == response) {
            selected << line << '\n';
        }
    }
    return selected.str();
}

inline std::string LoadDefinitionFromPrefix(const std::filesystem::path& prefix, std::string_view type)
{
    const auto first = type.find('/');
    const auto second = type.find('/', first + 1);
    if (first == std::string_view::npos || second == std::string_view::npos) {
        return {};
    }
    const std::string package(type.substr(0, first));
    const std::string kind(type.substr(first + 1, second - first - 1));
    const std::string name(type.substr(second + 1));
    const auto packageShare = prefix / "share" / package;
    if (kind == "msg") {
        std::ifstream input(packageShare / "msg" / (name + ".msg"));
        if (!input) {
            return {};
        }
        std::stringstream contents;
        contents << input.rdbuf();
        return contents.str();
    }
    if (kind == "srv") {
        static constexpr std::string_view kRequest = "_Request";
        static constexpr std::string_view kResponse = "_Response";
        const bool request = name.ends_with(kRequest);
        const bool response = name.ends_with(kResponse);
        if (!request && !response) {
            return {};
        }
        const auto suffixSize = request ? kRequest.size() : kResponse.size();
        return ServiceMessageDefinition(packageShare / "srv" / (name.substr(0, name.size() - suffixSize) + ".srv"),
                                        response);
    }
    return {};
}

} // namespace schema_detail

inline std::string LoadRos2MessageDefinitionFromEnvironment(std::string_view type)
{
    static constexpr const char* kPrefixVariables[] = {"AMENT_PREFIX_PATH", "COLCON_PREFIX_PATH", "CMAKE_PREFIX_PATH"};
    std::unordered_set<std::string> visited;
    for (const char* variable : kPrefixVariables) {
        const char* value = std::getenv(variable);
        if (value == nullptr) {
            continue;
        }
        std::istringstream prefixes(value);
        std::string prefix;
        while (std::getline(prefixes, prefix, ':')) {
            if (prefix.empty() || !visited.insert(prefix).second) {
                continue;
            }
            auto definition = schema_detail::LoadDefinitionFromPrefix(prefix, type);
            if (!definition.empty()) {
                return definition;
            }
        }
    }
    throw std::runtime_error("Cannot find ROS2 definition for " + std::string(type) +
                             " in AMENT_PREFIX_PATH, COLCON_PREFIX_PATH, or CMAKE_PREFIX_PATH");
}

inline ibmw::util::SchemaDescriptor BuildRos2SchemaDescriptor(std::string_view rootType,
                                                              const Ros2DefinitionLoader& loadDefinition)
{
    const std::string canonical = schema_detail::CanonicalRos2TypeName({}, rootType);
    const std::string data = schema_detail::CanonicalRos2SchemaFromDefinitions(canonical, loadDefinition);
    return ibmw::util::SchemaDescriptor{.type_name = "ros2:" + canonical,
                                        .serialization_type = "ros2",
                                        .schema_name = canonical,
                                        .schema_encoding = "ros2msg",
                                        .schema_data = data,
                                        .schema_hash = ibmw::util::ComputeSchemaHash(data)};
}

template <typename Ros2MessageType>
const ibmw_schema_support_base_t* GetRos2MessageSchemaSupport(
    Ros2DefinitionLoader loadDefinition = LoadRos2MessageDefinitionFromEnvironment)
{
    static const std::string kRos2TypeName = rosidl_generator_traits::name<Ros2MessageType>();
    static const ibmw::util::SchemaSupport kSchema(BuildRos2SchemaDescriptor(kRos2TypeName, loadDefinition));
    return kSchema.NativeHandle();
}

} // namespace ibmw::ros2
