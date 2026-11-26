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

#include "zenoh_discovery_protocol.h"

#include <memory>
#include <set>
#include <stdexcept>
#include <json/json.h>
#include <zenoh.h>

namespace ibmw::discovery::zenoh_protocol {
namespace {
constexpr int NIBBLE_BITS = 4;
constexpr int LOW_NIBBLE_MASK = 15;
// Deepest JSON nesting accepted in a discovery snapshot.
constexpr int MAX_JSON_NESTING_DEPTH = 32;

std::string ReadString(const Json::Value& value, const char* name, bool required = false)
{
    if (!value[name].isString() || (required && value[name].asString().empty())) {
        throw std::runtime_error(std::string("Invalid Zenoh discovery field: ") + name);
    }
    return value[name].asString();
}
// Reads one endpoint of a snapshot; `ids` holds the endpoint IDs read before.
DiscoveredEndpoint DecodeEndpoint(const Json::Value& item, const DiscoverySource& source, const std::string& instance,
                                  std::set<std::string>& ids)
{
    if (!item.isObject()) {
        throw std::runtime_error("Invalid Zenoh discovery endpoint.");
    }
    DiscoveredEndpoint endpoint{
        .source = source, .participant_id = instance, .endpoint_id = ReadString(item, "id", true)};
    if (!ids.insert(endpoint.endpoint_id).second) {
        throw std::runtime_error("Duplicate Zenoh endpoint ID.");
    }
    const auto role = ReadString(item, "role");
    if (role != "publisher" && role != "subscriber") {
        throw std::runtime_error("Invalid Zenoh endpoint role.");
    }
    endpoint.role = role == "publisher" ? EndpointRole::kPublisher : EndpointRole::kSubscriber;
    endpoint.topic_name = ReadString(item, "topic", true);
    endpoint.type_name = ReadString(item, "type", true);
    endpoint.wire_topic_name = ReadString(item, "key", true);
    if (!IsConcreteKey(endpoint.wire_topic_name)) {
        throw std::runtime_error("Zenoh discovery requires a concrete canonical key without NUL or wildcards.");
    }
    endpoint.serialization_type = ReadString(item, "serialization");
    if (!item["qos"].isObject()) {
        throw std::runtime_error("Invalid Zenoh endpoint QoS.");
    }
    for (const auto& name : item["qos"].getMemberNames()) {
        endpoint.qos.policies[name] = ReadString(item["qos"], name.c_str());
    }
    endpoint.available_drivers = {"zenoh"};
    endpoint.hidden = endpoint.topic_name.starts_with('_') || endpoint.topic_name.find("/_") != std::string::npos;
    return endpoint;
}
} // namespace

std::string DomainPrefix(std::string_view domain)
{
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "ibmw/discovery/v1/d";
    for (unsigned char byte : domain) {
        result += hex[byte >> NIBBLE_BITS];
        result += hex[byte & LOW_NIBBLE_MASK];
    }
    return result + '/';
}

std::string SnapshotKey(std::string_view domain, std::string_view instance)
{
    if (instance.empty() || instance.find_first_not_of("0123456789abcdef") != std::string_view::npos) {
        throw std::runtime_error("Invalid Zenoh discovery instance ID.");
    }
    return DomainPrefix(domain) + std::string(instance) + "/snapshot";
}

bool IsConcreteKey(std::string_view key) noexcept
{
    return !key.empty() && key.find('\0') == std::string_view::npos && key.find('*') == std::string_view::npos &&
           z_keyexpr_is_canon(key.data(), key.size()) == Z_OK;
}

std::string Encode(const Snapshot& snapshot)
{
    if (snapshot.endpoints.size() > MAX_ENDPOINTS) {
        throw std::runtime_error("Too many Zenoh discovery endpoints.");
    }
    Json::Value root(Json::objectValue);
    root["version"] = 1;
    root["instance"] = snapshot.instance;
    root["domain"] = snapshot.domain;
    root["revision"] = Json::UInt64(snapshot.revision);
    root["endpoints"] = Json::Value(Json::arrayValue);
    for (const auto& endpoint : snapshot.endpoints) {
        Json::Value item(Json::objectValue);
        item["id"] = endpoint.endpoint_id;
        item["role"] = endpoint.role == EndpointRole::kPublisher ? "publisher" : "subscriber";
        item["topic"] = endpoint.topic_name;
        item["type"] = endpoint.type_name;
        item["key"] = endpoint.wire_topic_name;
        item["serialization"] = endpoint.serialization_type;
        item["qos"] = Json::Value(Json::objectValue);
        for (const auto& [name, value] : endpoint.qos.policies) {
            item["qos"][name] = value;
        }
        root["endpoints"].append(std::move(item));
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    auto result = Json::writeString(writer, root);
    if (result.size() > MAX_SNAPSHOT_BYTES) {
        throw std::runtime_error("Zenoh discovery snapshot exceeds size limit.");
    }
    return result;
}

Snapshot Decode(std::string_view payload, std::string_view replyKey, const DiscoverySource& source)
{
    if (payload.empty() || payload.size() > MAX_SNAPSHOT_BYTES) {
        throw std::runtime_error("Invalid Zenoh discovery snapshot size.");
    }
    Json::CharReaderBuilder builder;
    builder["rejectDupKeys"] = true;
    builder["failIfExtra"] = true;
    builder["stackLimit"] = MAX_JSON_NESTING_DEPTH;
    Json::Value root;
    std::string error;
    const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    if (!reader->parse(payload.data(), payload.data() + payload.size(), &root, &error) || !root.isObject() ||
        !root["version"].isUInt() || root["version"].asUInt() != 1 || !root["revision"].isUInt64() ||
        !root["endpoints"].isArray() || root["endpoints"].size() > MAX_ENDPOINTS) {
        throw std::runtime_error("Invalid or unsupported Zenoh discovery snapshot.");
    }
    Snapshot result{.instance = ReadString(root, "instance", true),
                    .domain = ReadString(root, "domain"),
                    .revision = root["revision"].asUInt64()};
    if (result.domain != source.domain || replyKey != SnapshotKey(result.domain, result.instance)) {
        throw std::runtime_error("Zenoh discovery reply key or domain does not match its snapshot.");
    }
    std::set<std::string> ids;
    for (const auto& item : root["endpoints"]) {
        result.endpoints.push_back(DecodeEndpoint(item, source, result.instance, ids));
    }
    return result;
}
} // namespace ibmw::discovery::zenoh_protocol
