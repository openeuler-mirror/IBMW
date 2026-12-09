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

#include "dma_broker/tensor_spec.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace dma_broker {
namespace {
std::string Trim(const std::string& value)
{
    size_t begin = 0U;
    size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1U]))) {
        --end;
    }
    return value.substr(begin, end - begin);
}

std::string StripComment(const std::string& value)
{
    bool quoted = false;
    for (size_t i = 0U; i < value.size(); ++i) {
        if (value[i] == '"') {
            quoted = !quoted;
        } else if (value[i] == '#' && !quoted) {
            return Trim(value.substr(0U, i));
        }
    }
    return Trim(value);
}

bool QuotedString(const std::string& value, std::string& output) noexcept
{
    if (value.size() < 2U || value.front() != '"' || value.back() != '"') {
        return false;
    }
    output = value.substr(1U, value.size() - 2U);
    return output.find('"') == std::string::npos;
}

bool UnsignedValue(const std::string& value, uint32_t& output) noexcept
{
    char* end = nullptr;
    const auto parsed = std::strtoul(value.c_str(), &end, 10);
    if (!end || *end != '\0' || parsed > UINT32_MAX) {
        return false;
    }
    output = static_cast<uint32_t>(parsed);
    return true;
}

bool ParseShape(const std::string& value, TensorSpec& spec) noexcept
{
    if (value.size() < 2U || value.front() != '[' || value.back() != ']') {
        return false;
    }
    spec.rank = 0U;
    std::istringstream input{value.substr(1U, value.size() - 2U)};
    std::string token;
    while (std::getline(input, token, ',')) {
        token = Trim(token);
        if (token.empty() || spec.rank >= MAX_TENSOR_RANK) {
            return false;
        }
        char* end = nullptr;
        const auto dimension = std::strtoull(token.c_str(), &end, 10);
        if (!end || *end != '\0' || dimension == 0U) {
            return false;
        }
        spec.dimensions[spec.rank++] = static_cast<uint64_t>(dimension);
    }
    return spec.rank != 0U;
}

bool ParseDType(const std::string& value, TensorDType& dtype) noexcept
{
    if (value == "uint8") {
        dtype = TensorDType::UINT8;
        return true;
    }
    if (value == "uint16") {
        dtype = TensorDType::UINT16;
        return true;
    }
    if (value == "int32") {
        dtype = TensorDType::INT32;
        return true;
    }
    if (value == "float16") {
        dtype = TensorDType::FLOAT16;
        return true;
    }
    if (value == "float32") {
        dtype = TensorDType::FLOAT32;
        return true;
    }
    return false;
}

bool ParseLayout(const std::string& value, TensorLayout& layout) noexcept
{
    if (value == "opaque") {
        layout = TensorLayout::OPAQUE;
        return true;
    }
    if (value == "nchw") {
        layout = TensorLayout::NCHW;
        return true;
    }
    if (value == "nhwc") {
        layout = TensorLayout::NHWC;
        return true;
    }
    if (value == "chw") {
        layout = TensorLayout::CHW;
        return true;
    }
    if (value == "hwc") {
        layout = TensorLayout::HWC;
        return true;
    }
    return false;
}

std::string LineError(uint32_t line, const std::string& detail)
{
    return "line " + std::to_string(line) + ": " + detail;
}
} // namespace

uint64_t TensorSpec::ElementSize() const noexcept
{
    switch (dtype) {
        case TensorDType::UINT8:
            return 1U;
        case TensorDType::UINT16:
        case TensorDType::FLOAT16:
            return 2U;
        case TensorDType::INT32:
        case TensorDType::FLOAT32:
            return 4U;
    }
    return 0U;
}

uint64_t TensorSpec::ElementCount() const noexcept
{
    if (rank == 0U || rank > dimensions.size()) {
        return 0U;
    }
    uint64_t count = 1U;
    for (uint32_t i = 0U; i < rank; ++i) {
        if (dimensions[i] == 0U || count > std::numeric_limits<uint64_t>::max() / dimensions[i]) {
            return 0U;
        }
        count *= dimensions[i];
    }
    return count;
}

uint64_t TensorSpec::LogicalBytes() const noexcept
{
    const uint64_t count = ElementCount();
    const uint64_t width = ElementSize();
    return count != 0U && width != 0U && count <= std::numeric_limits<uint64_t>::max() / width ? count * width : 0U;
}

bool TensorSpec::IsValid() const noexcept
{
    return schemaVersion != 0U && LogicalBytes() != 0U;
}

const TensorSpec* TensorSpecConfig::Find(const std::string& topic) const noexcept
{
    for (uint32_t i = 0U; i < count; ++i) {
        if (topics[i].topic == topic) {
            return &topics[i].tensor;
        }
    }
    return nullptr;
}

namespace {
struct TensorTopicReader {
    TopicTensorSpec* current{nullptr};
    bool hasDType{false};
    bool hasLayout{false};
    bool hasShape{false};
    std::unordered_set<std::string> names;
};

bool FinishTensorTopic(TensorTopicReader& reader, std::string& error)
{
    if (!reader.current) {
        return true;
    }
    if (reader.current->topic.empty() || !reader.hasDType || !reader.hasLayout || !reader.hasShape ||
        !reader.current->tensor.IsValid()) {
        error = "incomplete or invalid [[npu_topics]] entry";
        return false;
    }
    if (!reader.names.insert(reader.current->topic).second) {
        error = "duplicate tensor topic: " + reader.current->topic;
        return false;
    }
    return true;
}

bool BeginTensorTopic(TensorTopicReader& reader, TensorSpecLoadResult& result)
{
    if (!FinishTensorTopic(reader, result.error)) {
        return false;
    }
    if (result.config.count >= result.config.topics.size()) {
        result.error = "too many tensor topics";
        return false;
    }
    reader.current = &result.config.topics[result.config.count++];
    reader.hasDType = reader.hasLayout = reader.hasShape = false;
    return true;
}

bool AssignTensorField(TensorTopicReader& reader, const std::string& key, const std::string& value)
{
    auto& current = *reader.current;
    std::string stringValue;
    if (key == "name") {
        return QuotedString(value, current.topic) && !current.topic.empty() && current.topic.size() < TOPIC_NAME_LENGTH;
    }
    if (key == "dtype") {
        reader.hasDType = QuotedString(value, stringValue) && ParseDType(stringValue, current.tensor.dtype);
        return reader.hasDType;
    }
    if (key == "layout") {
        reader.hasLayout = QuotedString(value, stringValue) && ParseLayout(stringValue, current.tensor.layout);
        return reader.hasLayout;
    }
    if (key == "shape") {
        reader.hasShape = ParseShape(value, current.tensor);
        return reader.hasShape;
    }
    return key == "schema_version" && UnsignedValue(value, current.tensor.schemaVersion) &&
           current.tensor.schemaVersion != 0U;
}

bool ReadTensorField(TensorTopicReader& reader, const std::string& line, uint32_t lineNumber, std::string& error)
{
    if (!reader.current) {
        error = LineError(lineNumber, "field outside [[npu_topics]]");
        return false;
    }
    const auto equals = line.find('=');
    if (equals == std::string::npos) {
        error = LineError(lineNumber, "expected key = value");
        return false;
    }
    const auto key = Trim(line.substr(0U, equals));
    const auto value = Trim(line.substr(equals + 1U));
    if (!AssignTensorField(reader, key, value)) {
        error = LineError(lineNumber, "invalid or unknown tensor field: " + key);
        return false;
    }
    return true;
}

void ReadTensorConfig(std::ifstream& input, TensorSpecLoadResult& result)
{
    TensorTopicReader reader;
    std::string line;
    uint32_t lineNumber = 0U;
    while (std::getline(input, line)) {
        ++lineNumber;
        line = StripComment(line);
        if (line.empty()) {
            continue;
        }
        const bool valid = line == "[[npu_topics]]" ? BeginTensorTopic(reader, result)
                                                    : ReadTensorField(reader, line, lineNumber, result.error);
        if (!valid) {
            result.hasError = true;
            return;
        }
    }
    if (!FinishTensorTopic(reader, result.error) || result.config.count == 0U) {
        result.hasError = true;
        if (result.error.empty()) {
            result.error = "tensor config contains no topics";
        }
    }
}
} // namespace

TensorSpecLoadResult LoadTensorSpecConfig(const std::string& path) noexcept
{
    TensorSpecLoadResult result{};
    try {
        std::ifstream input{path};
        if (!input) {
            result.hasError = true;
            result.error = "cannot open tensor config: " + path;
            return result;
        }
        ReadTensorConfig(input, result);
    } catch (...) {
        result.hasError = true;
        result.error = "exception while parsing tensor config";
    }
    return result;
}

const char* TensorDTypeName(TensorDType dtype) noexcept
{
    switch (dtype) {
        case TensorDType::UINT8:
            return "uint8";
        case TensorDType::UINT16:
            return "uint16";
        case TensorDType::INT32:
            return "int32";
        case TensorDType::FLOAT16:
            return "float16";
        case TensorDType::FLOAT32:
            return "float32";
    }
    return "unknown";
}

const char* TensorLayoutName(TensorLayout layout) noexcept
{
    switch (layout) {
        case TensorLayout::OPAQUE:
            return "opaque";
        case TensorLayout::NCHW:
            return "nchw";
        case TensorLayout::NHWC:
            return "nhwc";
        case TensorLayout::CHW:
            return "chw";
        case TensorLayout::HWC:
            return "hwc";
    }
    return "unknown";
}

} // namespace dma_broker
