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

#include <gtest/gtest.h>

TEST(TensorSpec, LoadsConfiguredNchwTensor)
{
    const auto result = dma_broker::LoadTensorSpecConfig(DMA_BROKER_TENSOR_SPEC_TEST_CONFIG);
    ASSERT_FALSE(result.hasError) << result.error;
    const auto* spec = result.config.Find("/npu/demo_tensor");
    ASSERT_NE(spec, nullptr);
    EXPECT_EQ(spec->dtype, dma_broker::TensorDType::UINT8);
    EXPECT_EQ(spec->layout, dma_broker::TensorLayout::NCHW);
    EXPECT_EQ(spec->rank, 4U);
    EXPECT_EQ(spec->dimensions[0], 1U);
    EXPECT_EQ(spec->dimensions[1], 3U);
    EXPECT_EQ(spec->dimensions[2], 800U);
    EXPECT_EQ(spec->dimensions[3], 1280U);
    EXPECT_EQ(spec->LogicalBytes(), 3'072'000U);
}

TEST(TensorSpec, RejectsOverflowingShape)
{
    dma_broker::TensorSpec spec{};
    spec.rank = 2U;
    spec.dimensions[0] = UINT64_MAX;
    spec.dimensions[1] = 2U;
    EXPECT_FALSE(spec.IsValid());
    EXPECT_EQ(spec.LogicalBytes(), 0U);
}
