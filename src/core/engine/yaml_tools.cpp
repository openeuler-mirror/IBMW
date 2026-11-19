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
    std::string closest_match;
    size_t min_distance = 4;

    for (YAML::const_iterator it = node.begin(); it != node.end(); ++it) {
        const std::string& key = it->first.as<std::string>();
        size_t distance = LevenshteinDistance(key, target);
        if (distance < min_distance) {
            min_distance = distance;
            closest_match = key;
        }
    }
    return closest_match;
}

std::string CheckYamlNodes(YAML::Node standard_node, YAML::Node checked_node, const std::string& path, uint32_t level)
{
    std::stringstream msg;

    if (!checked_node) {
        return msg.str();
    }

    if (!standard_node) {
        msg << "- Unused options: '" << path << "'" << std::endl;
        return msg.str();
    }

    // avoid yaml node recursion depth
    constexpr uint32_t MAX_CHECK_DEPTH = 20;
    if (level >= MAX_CHECK_DEPTH) {
        return msg.str();
    }

    switch (checked_node.Type()) {
        case YAML::NodeType::Sequence:
            if (!standard_node.IsSequence()) {
                msg << "- Unused options: '" << path << "'" << std::endl;
            } else {
                for (size_t i = 0; i < checked_node.size(); ++i) {
                    if (i >= standard_node.size()) {
                        msg << "- Unused options: '" << path << "[" << checked_node[i] << "]'" << std::endl;
                    } else {
                        msg << CheckYamlNodes(standard_node[i], checked_node[i], path + "[" + std::to_string(i) + "]",
                                              level + 1);
                    }
                }
            }
            break;
        case YAML::NodeType::Map:
            if (!standard_node.IsMap()) {
                msg << "ConfigurationName Warning: '" << path << "'" << std::endl;
            } else {
                for (YAML::const_iterator it = checked_node.begin(); it != checked_node.end(); ++it) {
                    const std::string& key = it->first.as<std::string>();
                    if (!standard_node[key]) {
                        msg << "- Unused options: '" << path << "." << key << "'!";

                        std::string closest_match = FindClosestMatch(standard_node, key);
                        if (!closest_match.empty()) {
                            msg << " Did you mean: '" << path << "." << closest_match << "'?" << std::endl;
                        } else {
                            msg << std::endl;
                        }
                    } else {
                        msg << CheckYamlNodes(standard_node[key], checked_node[key], path + "." + key, level + 1);
                    }
                }
            }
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
