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
#include <unordered_map>

#include <yaml-cpp/yaml.h>

#include "dds_ext/loaned_message.h"

namespace ibmw::extensions::dds_extension {

/**
 * @brief Zero-copy configuration bus
 *
 * Loads and manages zero-copy config at global and per-topic levels.
 */
class ZeroCopyConfigBus {
public:
    ZeroCopyConfigBus() = default;
    ~ZeroCopyConfigBus() = default;

    bool LoadGlobalConfig(const YAML::Node& config)
    {
        if (!config["zero_copy"]) {
            return true;
        }

        auto zc = config["zero_copy"];

        if (zc["mode"]) {
            global_config_.mode = ParseMode(zc["mode"].as<std::string>());
        }
        if (zc["log_level"]) {
            global_config_.log_level = ParseLogLevel(zc["log_level"].as<std::string>());
        }
        if (zc["monitoring"]) {
            global_config_.monitoring_enabled = zc["monitoring"].as<bool>();
        }
        if (zc["monitoring_interval"]) {
            global_config_.monitoring_interval_sec = zc["monitoring_interval"].as<uint32_t>();
        }

        return true;
    }

    bool LoadTopicConfig(const std::string& topicName, const YAML::Node& config)
    {
        if (!config["zero_copy"]) {
            return true;
        }

        auto zc = config["zero_copy"];
        ZeroCopyConfig topicConfig = global_config_;

        if (zc["mode"]) {
            topicConfig.mode = ParseMode(zc["mode"].as<std::string>());
        }
        if (zc["log_level"]) {
            topicConfig.log_level = ParseLogLevel(zc["log_level"].as<std::string>());
        }
        if (zc["monitoring"]) {
            topicConfig.monitoring_enabled = zc["monitoring"].as<bool>();
        }
        if (zc["monitoring_interval"]) {
            topicConfig.monitoring_interval_sec = zc["monitoring_interval"].as<uint32_t>();
        }

        topic_configs_[topicName] = topicConfig;
        return true;
    }

    const ZeroCopyConfig& GetConfig(const std::string& topicName) const
    {
        auto it = topic_configs_.find(topicName);
        if (it != topic_configs_.end()) {
            return it->second;
        }
        return global_config_;
    }

    const ZeroCopyConfig& GetGlobalConfig() const { return global_config_; }

    void SetGlobalConfig(const ZeroCopyConfig& config) { global_config_ = config; }
    void SetTopicConfig(const std::string& topicName, const ZeroCopyConfig& config)
    {
        topic_configs_[topicName] = config;
    }

    void Clear()
    {
        global_config_ = ZeroCopyConfig::Auto();
        topic_configs_.clear();
    }

private:
    ZeroCopyConfig::Mode ParseMode(const std::string& modeStr)
    {
        if (modeStr == "auto") {
            return ZeroCopyConfig::Mode::AUTO;
        }
        if (modeStr == "strict") {
            return ZeroCopyConfig::Mode::STRICT;
        }
        if (modeStr == "compat") {
            return ZeroCopyConfig::Mode::COMPAT;
        }
        return ZeroCopyConfig::Mode::AUTO;
    }

    ZeroCopyConfig::LogLevel ParseLogLevel(const std::string& levelStr)
    {
        if (levelStr == "debug") {
            return ZeroCopyConfig::LogLevel::DEBUG;
        }
        if (levelStr == "info") {
            return ZeroCopyConfig::LogLevel::INFO;
        }
        if (levelStr == "warn") {
            return ZeroCopyConfig::LogLevel::WARN;
        }
        if (levelStr == "error") {
            return ZeroCopyConfig::LogLevel::ERROR;
        }
        if (levelStr == "off") {
            return ZeroCopyConfig::LogLevel::OFF;
        }
        return ZeroCopyConfig::LogLevel::WARN;
    }

private:
    ZeroCopyConfig global_config_ = ZeroCopyConfig::Auto();
    std::unordered_map<std::string, ZeroCopyConfig> topic_configs_;
};

} // namespace ibmw::extensions::dds_extension
