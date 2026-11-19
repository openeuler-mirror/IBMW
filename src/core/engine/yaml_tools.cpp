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

#include "engine/yaml_tools.h"

#include <vector>

#include "base/string_util.h"

namespace ibmw::runtime::core::util {

size_t LevenshteinDistance(const std::string& s1, const std::string& s2)
{
    const size_t len1 = s1.size();
    const size_t len2 = s2.size();
    std::vector<std::vector<size_t>> dp(len1 + 1, std::vector<size_t>(len2 + 1));

    for (size_t i = 0; i <= len1; ++i) {
        dp[i][0] = i;
    }
    for (size_t j = 0; j <= len2; ++j) {
        dp[0][j] = j;
    }

    for (size_t i = 1; i <= len1; ++i) {
        for (size_t j = 1; j <= len2; ++j) {
            if (s1[i - 1] == s2[j - 1]) {
                dp[i][j] = dp[i - 1][j - 1];
            } else {
                dp[i][j] = std::min({dp[i - 1][j], dp[i][j - 1], dp[i - 1][j - 1]}) + 1;
            }
        }
    }
    return dp[len1][len2];
}

std::string FindClosestMatch(const YAML::Node& node, const std::string& target)
{
    std::string closestMatch;
    size_t minDistance = 4;

    for (YAML::const_iterator it = node.begin(); it != node.end(); ++it) {
        const std::string& key = it->first.as<std::string>();
        size_t distance = LevenshteinDistance(key, target);
        if (distance < minDistance) {
            minDistance = distance;
            closestMatch = key;
        }
    }
    return closestMatch;
}

namespace {

void CheckYamlSequence(YAML::Node standardNode, YAML::Node checkedNode, const std::string& path, uint32_t level,
                       std::stringstream& msg)
{
    if (!standardNode.IsSequence()) {
        msg << "- Unused options: '" << path << "'" << std::endl;
        return;
    }
    for (size_t i = 0; i < checkedNode.size(); ++i) {
        if (i >= standardNode.size()) {
            msg << "- Unused options: '" << path << "[" << checkedNode[i] << "]'" << std::endl;
        } else {
            msg << CheckYamlNodes(standardNode[i], checkedNode[i], path + "[" + std::to_string(i) + "]", level + 1);
        }
    }
}

void CheckYamlMap(YAML::Node standardNode, YAML::Node checkedNode, const std::string& path, uint32_t level,
                  std::stringstream& msg)
{
    if (!standardNode.IsMap()) {
        msg << "ConfigurationName Warning: '" << path << "'" << std::endl;
        return;
    }
    for (YAML::const_iterator it = checkedNode.begin(); it != checkedNode.end(); ++it) {
        const std::string& key = it->first.as<std::string>();
        if (standardNode[key]) {
            msg << CheckYamlNodes(standardNode[key], checkedNode[key], path + "." + key, level + 1);
            continue;
        }
        msg << "- Unused options: '" << path << "." << key << "'!";

        std::string closestMatch = FindClosestMatch(standardNode, key);
        if (!closestMatch.empty()) {
            msg << " Did you mean: '" << path << "." << closestMatch << "'?" << std::endl;
        } else {
            msg << std::endl;
        }
    }
}

} // namespace

std::string CheckYamlNodes(YAML::Node standardNode, YAML::Node checkedNode, const std::string& path, uint32_t level)
{
    std::stringstream msg;

    if (!checkedNode) {
        return msg.str();
    }

    if (!standardNode) {
        msg << "- Unused options: '" << path << "'" << std::endl;
        return msg.str();
    }

    // avoid yaml node recursion depth
    constexpr uint32_t maxCheckDepth = 20;
    if (level >= maxCheckDepth) {
        return msg.str();
    }

    switch (checkedNode.Type()) {
        case YAML::NodeType::Sequence:
            CheckYamlSequence(standardNode, checkedNode, path, level, msg);
            break;
        case YAML::NodeType::Map:
            CheckYamlMap(standardNode, checkedNode, path, level, msg);
            break;
        default:
            break;
    }

    return msg.str();
}

namespace {

void ReplaceEnvVarsInNode(YAML::Node node, std::vector<YAML::Node>& replaced)
{
    switch (node.Type()) {
        case YAML::NodeType::Scalar: {
            if (node.Scalar().find("${") == std::string::npos) {
                return;
            }
            // An alias shares the node: expand it once, inserted values are not expanded again.
            for (const auto& done : replaced) {
                if (done.is(node)) {
                    return;
                }
            }
            // A plain (unquoted) scalar that expands to "", "~" or "null" is Null,
            // as it was when the text was substituted before parsing.
            const bool plain = node.Tag() == "?";
            auto value = ibmw::common::util::ReplaceEnvVars(node.Scalar());
            if (plain && YAML::IsNullString(value)) {
                node = YAML::Null;
            } else {
                node = value;
            }
            replaced.push_back(node);
            break;
        }
        case YAML::NodeType::Sequence:
            for (auto child : node) {
                ReplaceEnvVarsInNode(child, replaced);
            }
            break;
        case YAML::NodeType::Map:
            for (auto it = node.begin(); it != node.end(); ++it) {
                ReplaceEnvVarsInNode(it->first, replaced);
                ReplaceEnvVarsInNode(it->second, replaced);
            }
            break;
        default:
            break;
    }
}

} // namespace

void ReplaceEnvVarsInScalars(YAML::Node node)
{
    std::vector<YAML::Node> replaced;
    ReplaceEnvVarsInNode(node, replaced);
}

} // namespace ibmw::runtime::core::util
