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

#ifndef DMA_BROKER_TENSOR_SPEC_HPP
#define DMA_BROKER_TENSOR_SPEC_HPP

#include "dma_broker/constants.h"

#include <array>
#include <cstdint>
#include <string>

namespace dma_broker {

constexpr uint32_t MAX_TENSOR_RANK = 8U;

enum class TensorDType : uint32_t {
    UINT8 = 0U,
    UINT16 = 1U,
    INT32 = 2U,
    FLOAT16 = 3U,
    FLOAT32 = 4U,
};

enum class TensorLayout : uint32_t {
    OPAQUE = 0U,
    NCHW = 1U,
    NHWC = 2U,
    CHW = 3U,
    HWC = 4U,
};

struct TensorSpec {
    TensorDType dtype{TensorDType::UINT8};
    TensorLayout layout{TensorLayout::OPAQUE};
    uint32_t rank{0U};
    std::array<uint64_t, MAX_TENSOR_RANK> dimensions{};
    uint32_t schemaVersion{1U};

    uint64_t ElementSize() const noexcept;
    uint64_t ElementCount() const noexcept;
    uint64_t LogicalBytes() const noexcept;
    bool IsValid() const noexcept;
};

struct TopicTensorSpec {
    std::string topic;
    TensorSpec tensor{};
};

struct TensorSpecConfig {
    std::array<TopicTensorSpec, MAX_TOPICS> topics{};
    uint32_t count{0U};

    const TensorSpec* Find(const std::string& topic) const noexcept;
};

struct TensorSpecLoadResult {
    bool hasError{false};
    TensorSpecConfig config{};
    std::string error;
};

TensorSpecLoadResult LoadTensorSpecConfig(const std::string& path) noexcept;
const char* TensorDTypeName(TensorDType dtype) noexcept;
const char* TensorLayoutName(TensorLayout layout) noexcept;

} // namespace dma_broker

#endif // DMA_BROKER_TENSOR_SPEC_HPP
