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

#include "dma_broker/roudi/roudi_config.h"

#include "dma_broker/dma_broker_types.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace dma_broker {
namespace {
std::string Trim(const std::string& s) noexcept
{
    auto begin = s.begin();
    auto end = s.end();
    while (begin != end && std::isspace(static_cast<unsigned char>(*begin))) {
        ++begin;
    }
    while (end != begin && std::isspace(static_cast<unsigned char>(*(end - 1)))) {
        --end;
    }
    return std::string{begin, end};
}

std::string StripCommentAndTrim(const std::string& s) noexcept
{
    bool inString = false;
    for (size_t i = 0U; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            inString = !inString;
        } else if (c == '#' && !inString) {
            return Trim(s.substr(0U, i));
        }
    }
    return Trim(s);
}

bool ParseQuotedString(const std::string& token, std::string& out, std::string& error) noexcept
{
    if (token.size() < 2U || token.front() != '"' || token.back() != '"') {
        error = "expected double-quoted string";
        return false;
    }
    out = token.substr(1U, token.size() - 2U);
    if (out.find('"') != std::string::npos) {
        error = "embedded double quotes are not supported";
        return false;
    }
    return true;
}

bool ParseUnsigned(const std::string& token, uint32_t& out, std::string& error) noexcept
{
    if (token.empty()) {
        error = "empty integer";
        return false;
    }
    std::string digits;
    digits.reserve(token.size());
    for (const char c : token) {
        if (c == '_') {
            continue;
        }
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            error = "expected unsigned integer (digits and '_' only)";
            return false;
        }
        digits.push_back(c);
    }
    if (digits.empty()) {
        error = "integer has no digits";
        return false;
    }
    char* parseEnd = nullptr;
    const unsigned long value = std::strtoul(digits.c_str(), &parseEnd, 10);
    if (parseEnd == nullptr || *parseEnd != '\0') {
        error = "could not parse integer";
        return false;
    }
    if (value > UINT32_MAX) {
        error = "integer overflows uint32_t";
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

bool ParseBoolean(const std::string& token, bool& out, std::string& error) noexcept
{
    if (token == "true") {
        out = true;
        return true;
    }
    if (token == "false") {
        out = false;
        return true;
    }
    error = "expected boolean true or false";
    return false;
}

bool IsPowerOfTwo(uint32_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

bool SplitKeyValue(const std::string& line, std::string& key, std::string& value, std::string& error) noexcept
{
    const auto eq = line.find('=');
    if (eq == std::string::npos) {
        error = "expected key = value";
        return false;
    }
    key = Trim(line.substr(0U, eq));
    value = Trim(line.substr(eq + 1U));
    if (key.empty()) {
        error = "empty key";
        return false;
    }
    if (value.empty()) {
        error = "empty value";
        return false;
    }
    return true;
}

bool AssignDmaRegistration(PoolSpec& pool, const std::string& value, std::string& error) noexcept
{
    std::string mode;
    if (!ParseQuotedString(value, mode, error)) {
        return false;
    }
    if (mode == "none") {
        pool.dmaRegistration = PoolSpec::DmaRegistration::NONE;
    } else if (mode == "ascend_p2p") {
        pool.dmaRegistration = PoolSpec::DmaRegistration::ASCEND_P2P;
    } else if (mode == "cpu_pages") {
        pool.dmaRegistration = PoolSpec::DmaRegistration::CPU_PAGES;
    } else {
        error = "dma_registration must be none, ascend_p2p or cpu_pages";
        return false;
    }
    return true;
}

bool AssignPoolKind(PoolSpec& pool, const std::string& value, std::string& error) noexcept
{
    std::string kind;
    if (!ParseQuotedString(value, kind, error)) {
        return false;
    }
    if (kind == "general") {
        pool.kind = PayloadPoolKind::GENERAL;
    } else if (kind == "specialized") {
        pool.kind = PayloadPoolKind::SPECIALIZED;
    } else {
        error = "pool kind must be \"general\" or \"specialized\"";
        return false;
    }
    pool.kindSet = true;
    return true;
}

bool AssignMemoryDomain(PoolSpec& pool, const std::string& value, std::string& error) noexcept
{
    std::string domain;
    if (!ParseQuotedString(value, domain, error)) {
        return false;
    }
    if (domain == "cpu_shm") {
        pool.payloadMemoryDomain = PayloadMemoryDomain::CPU_SHM;
    } else if (domain == "npu_hbm") {
        pool.payloadMemoryDomain = PayloadMemoryDomain::NPU_HBM;
    } else {
        error = "payload_memory_domain must be \"cpu_shm\" or \"npu_hbm\"";
        return false;
    }
    pool.payloadMemoryDomainSet = true;
    return true;
}

bool AssignSharingMethod(PoolSpec& pool, const std::string& value, std::string& error) noexcept
{
    std::string sharingMethod;
    if (!ParseQuotedString(value, sharingMethod, error)) {
        return false;
    }
    constexpr std::pair<const char*, PayloadMemorySharingMethod> methods[] = {
        {"none", PayloadMemorySharingMethod::NONE},
        {"cann", PayloadMemorySharingMethod::CANN_IPC},
        {"devmm_p2p", PayloadMemorySharingMethod::DEVMM_P2P},
        {"posix_shm", PayloadMemorySharingMethod::POSIX_SHM}};
    for (const auto& [name, method] : methods) {
        if (sharingMethod == name) {
            pool.sharingMethod = method;
            pool.sharingMethodSet = true;
            return true;
        }
    }
    error = "sharing_method must be \"none\", \"posix_shm\", \"cann\", or \"devmm_p2p\"";
    return false;
}

bool AssignPoolField(PoolSpec& pool, const std::string& key, const std::string& value, std::string& error) noexcept
{
    if (key == "allocation_alignment") {
        return ParseUnsigned(value, pool.allocationAlignment, error);
    }
    if (key == "dma_registration") {
        return AssignDmaRegistration(pool, value, error);
    }
    if (key == "name") {
        return ParseQuotedString(value, pool.name, error);
    }
    if (key == "kind") {
        return AssignPoolKind(pool, value, error);
    }
    if (key == "chunk_size") {
        return ParseUnsigned(value, pool.chunkSize, error);
    }
    if (key == "chunk_count") {
        return ParseUnsigned(value, pool.chunkCount, error);
    }
    // "memory_domain" remains an input-only compatibility alias.
    if (key == "payload_memory_domain" || key == "memory_domain") {
        return AssignMemoryDomain(pool, value, error);
    }
    // "storage" and "backend" remain input-only compatibility aliases.
    if (key == "sharing_method" || key == "storage" || key == "backend") {
        return AssignSharingMethod(pool, value, error);
    }
    if (key == "device_id") {
        return ParseUnsigned(value, pool.deviceId, error);
    }
    if (key == "alignment") {
        return ParseUnsigned(value, pool.alignment, error);
    }
    error = "unknown pool field: " + key;
    return false;
}

bool AssignTopicField(TopicSpec& topic, const std::string& key, const std::string& value, std::string& error) noexcept
{
    if (key == "name") {
        return ParseQuotedString(value, topic.name, error);
    }
    if (key == "pool") {
        return ParseQuotedString(value, topic.pool, error);
    }
    if (key == "ros_type") {
        if (!ParseQuotedString(value, topic.rosType, error)) {
            return false;
        }
        if (topic.rosType.empty()) {
            error = "ros_type must not be empty";
            return false;
        }
        return true;
    }
    error = "unknown topic field: " + key;
    return false;
}

bool AssignBrokerField(BrokerOptions& broker, const std::string& key, const std::string& value,
                       std::string& error) noexcept
{
    if (key == "management_backend") {
        std::string backend;
        if (!ParseQuotedString(value, backend, error)) {
            return false;
        }
        if (backend != "shm" && backend != "kernel") {
            error = "management_backend must be shm or kernel";
            return false;
        }
        broker.kernelManagement = backend == "kernel";
        return true;
    }
    if (key == "allow_larger_pool_fallback") {
        return ParseBoolean(value, broker.allowLargerPoolFallback, error);
    }
    if (key == "default_max_held_per_subscriber") {
        return ParseUnsigned(value, broker.defaultMaxHeldPerSubscriber, error);
    }
    error = "unknown broker field: " + key;
    return false;
}

bool ValidatePoolBasics(const PoolSpec& pool, bool kernelManagement, std::unordered_set<std::string>& poolNames,
                        std::string& error) noexcept
{
    if (pool.name.empty()) {
        error = "pool has empty name";
        return false;
    }
    if (pool.name.size() >= POOL_NAME_LENGTH) {
        error = "pool name is too long: " + pool.name;
        return false;
    }
    if (pool.chunkSize == 0U) {
        error = "pool '" + pool.name + "' has chunk_size = 0";
        return false;
    }
    if (pool.chunkCount == 0U) {
        error = "pool '" + pool.name + "' has chunk_count = 0";
        return false;
    }
    if (!poolNames.insert(pool.name).second) {
        error = "duplicate pool name: " + pool.name;
        return false;
    }
    if (!pool.kindSet) {
        error = "pool '" + pool.name + "' is missing kind";
        return false;
    }
    if (pool.alignment != 0U && !IsPowerOfTwo(pool.alignment)) {
        error = "pool '" + pool.name + "' alignment must be zero or a power of two";
        return false;
    }
    if ((pool.allocationAlignment && !IsPowerOfTwo(pool.allocationAlignment)) ||
        (kernelManagement && pool.chunkCount > 64U)) {
        error = "invalid allocation_alignment or kernel pool chunk_count exceeds 64";
        return false;
    }
    return true;
}

bool ValidateCpuPool(const PoolSpec& pool, bool kernelManagement, std::string& error) noexcept
{
    if (pool.dmaRegistration == PoolSpec::DmaRegistration::ASCEND_P2P) {
        error = "ascend_p2p registration requires a kernel-managed CANN HBM pool";
        return false;
    }
    if (pool.dmaRegistration == PoolSpec::DmaRegistration::CPU_PAGES &&
        (!kernelManagement || pool.kind != PayloadPoolKind::SPECIALIZED ||
         pool.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM || pool.alignment < 4096 ||
         pool.chunkSize % 4096 || pool.allocationAlignment < 4096)) {
        error = "cpu_pages requires a kernel specialized POSIX SHM pool with page-aligned chunks";
        return false;
    }
    if (pool.sharingMethod != PayloadMemorySharingMethod::NONE &&
        pool.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM) {
        error = "CPU pool '" + pool.name + "' must use sharing_method = \"none\" or \"posix_shm\"";
        return false;
    }
    if (pool.deviceId != INVALID_DEVICE_ID) {
        error = "CPU pool '" + pool.name + "' must not set device_id";
        return false;
    }

    return true;
}

bool ValidateNpuPool(const PoolSpec& pool, bool kernelManagement, std::string& error) noexcept
{
    if (pool.dmaRegistration == PoolSpec::DmaRegistration::CPU_PAGES) {
        error = "cpu_pages registration requires a CPU pool";
        return false;
    }
    if (pool.dmaRegistration == PoolSpec::DmaRegistration::ASCEND_P2P &&
        (!kernelManagement || pool.sharingMethod != PayloadMemorySharingMethod::CANN_IPC)) {
        error = "ascend_p2p registration requires a kernel-managed CANN HBM pool";
        return false;
    }
    if (pool.kind != PayloadPoolKind::SPECIALIZED) {
        error = "NPU pool '" + pool.name + "' must be specialized";
        return false;
    }
    if (!pool.sharingMethodSet || pool.sharingMethod == PayloadMemorySharingMethod::NONE ||
        pool.sharingMethod == PayloadMemorySharingMethod::POSIX_SHM) {
        error = "NPU pool '" + pool.name + "' must select an external sharing_method";
        return false;
    }
    if (pool.deviceId == INVALID_DEVICE_ID) {
        error = "NPU pool '" + pool.name + "' must set device_id";
        return false;
    }
    return true;
}

using PoolKinds = std::unordered_map<std::string, PayloadPoolKind>;

bool ValidatePools(const BrokerConfig& cfg, PoolKinds& poolKinds, std::string& error) noexcept
{
    std::unordered_set<std::string> poolNames;
    std::unordered_set<uint32_t> generalCapacities;
    uint32_t totalChunks = 0U;
    for (const auto& pool : cfg.pools) {
        const bool kernelManagement = cfg.broker.kernelManagement;
        if (!ValidatePoolBasics(pool, kernelManagement, poolNames, error)) {
            return false;
        }
        const bool valid = pool.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                               ? ValidateCpuPool(pool, kernelManagement, error)
                               : ValidateNpuPool(pool, kernelManagement, error);
        if (!valid) {
            return false;
        }
        if (pool.kind == PayloadPoolKind::GENERAL && !generalCapacities.insert(pool.chunkSize).second) {
            error = "general pools must have unique chunk_size values; duplicate " + std::to_string(pool.chunkSize);
            return false;
        }
        if (pool.chunkCount > MAX_TOTAL_CHUNKS - totalChunks) {
            error = "configuration declares more chunks than MAX_TOTAL_CHUNKS";
            return false;
        }
        totalChunks += pool.chunkCount;
        poolKinds.emplace(pool.name, pool.kind);
    }
    return true;
}

bool ValidateTopics(const BrokerConfig& cfg, const PoolKinds& poolKinds, std::string& error) noexcept
{
    std::unordered_set<std::string> topicNames;
    std::unordered_set<std::string> boundSpecializedPools;
    for (const auto& topic : cfg.topics) {
        if (topic.rosType.size() >= ROS_TYPE_NAME_LENGTH ||
            topic.rosType.find_first_of(" \t\r\n") != std::string::npos) {
            error = "invalid ros_type for topic: " + topic.name;
            return false;
        }
        if (topic.name.empty()) {
            error = "topic has empty name";
            return false;
        }
        if (topic.name.size() >= TOPIC_NAME_LENGTH) {
            error = "topic name is too long: " + topic.name;
            return false;
        }
        if (topic.pool.empty()) {
            error = "topic '" + topic.name + "' has empty pool reference";
            return false;
        }
        const auto pool = poolKinds.find(topic.pool);
        if (pool == poolKinds.end()) {
            error = "topic '" + topic.name + "' references unknown pool '" + topic.pool + "'";
            return false;
        }
        if (pool->second != PayloadPoolKind::SPECIALIZED) {
            error = "topic '" + topic.name + "' must reference a specialized pool";
            return false;
        }
        if (!boundSpecializedPools.insert(topic.pool).second) {
            error = "specialized pool '" + topic.pool + "' is bound to more than one topic";
            return false;
        }
        if (!topicNames.insert(topic.name).second) {
            error = "duplicate topic name: " + topic.name;
            return false;
        }
    }

    for (const auto& pool : cfg.pools) {
        if (pool.kind == PayloadPoolKind::SPECIALIZED && boundSpecializedPools.count(pool.name) == 0U) {
            error = "specialized pool '" + pool.name + "' is not bound to a topic";
            return false;
        }
    }
    return true;
}

bool Validate(const BrokerConfig& cfg, std::string& error) noexcept
{
    if (cfg.broker.defaultMaxHeldPerSubscriber == 0U ||
        cfg.broker.defaultMaxHeldPerSubscriber > MAX_HELD_PER_SUBSCRIBER) {
        error = "default_max_held_per_subscriber must be in [1, " + std::to_string(MAX_HELD_PER_SUBSCRIBER) + "]";
        return false;
    }
    if (cfg.pools.empty()) {
        error = "configuration must declare at least one pool";
        return false;
    }
    if (cfg.pools.size() > MAX_POOLS) {
        error = "configuration declares more pools than MAX_POOLS";
        return false;
    }
    if (cfg.topics.size() > MAX_TOPICS) {
        error = "configuration declares more topics than MAX_TOPICS";
        return false;
    }
    PoolKinds poolKinds;
    return ValidatePools(cfg, poolKinds, error) && ValidateTopics(cfg, poolKinds, error);
}

std::string MakeLineError(uint32_t lineno, const std::string& detail) noexcept
{
    std::ostringstream out;
    out << "line " << lineno << ": " << detail;
    return out.str();
}

bool ReadConfigLine(BrokerConfig& cfg, std::string& currentSection, bool& brokerSectionSeen, const std::string& line,
                    std::string& error) noexcept
{
    if (line.size() >= 4U && line.substr(0U, 2U) == "[[" && line.substr(line.size() - 2U) == "]]") {
        const std::string section = Trim(line.substr(2U, line.size() - 4U));
        if (section == "pools") {
            cfg.pools.emplace_back();
        } else if (section == "topics") {
            cfg.topics.emplace_back();
        } else {
            error = "unknown section [[" + section + "]]";
            return false;
        }
        currentSection = section;
        return true;
    }
    if (line.size() >= 2U && line.front() == '[' && line.back() == ']') {
        const std::string section = Trim(line.substr(1U, line.size() - 2U));
        if (section != "broker") {
            error = "unknown section [" + section + "]";
            return false;
        }
        if (brokerSectionSeen) {
            error = "duplicate [broker] section";
            return false;
        }
        brokerSectionSeen = true;
        currentSection = section;
        return true;
    }
    if (currentSection.empty()) {
        error = "key outside any section";
        return false;
    }

    std::string key;
    std::string value;
    if (!SplitKeyValue(line, key, value, error)) {
        return false;
    }
    if (currentSection == "broker") {
        return AssignBrokerField(cfg.broker, key, value, error);
    }
    if (currentSection == "pools") {
        return AssignPoolField(cfg.pools.back(), key, value, error);
    }
    return AssignTopicField(cfg.topics.back(), key, value, error);
}

} // namespace

ConfigLoadResult LoadBrokerConfig(const std::string& path) noexcept
{
    std::ifstream in{path};
    if (!in) {
        return ConfigLoadResult{true, {}, "cannot open config file: " + path};
    }

    BrokerConfig cfg;
    std::string currentSection;
    bool brokerSectionSeen = false;
    std::string line;
    uint32_t lineno = 0U;
    std::string error;
    while (std::getline(in, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string stripped = StripCommentAndTrim(line);
        if (!stripped.empty() && !ReadConfigLine(cfg, currentSection, brokerSectionSeen, stripped, error)) {
            return ConfigLoadResult{true, {}, MakeLineError(lineno, error)};
        }
    }
    if (!Validate(cfg, error)) {
        return ConfigLoadResult{true, {}, error};
    }
    return ConfigLoadResult{false, std::move(cfg), {}};
}

} // namespace dma_broker
