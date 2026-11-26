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

#include "extension_api/ibmw_reporter_v1.h"

#include <cstddef>
#include <type_traits>

#include <gtest/gtest.h>

static_assert(std::is_standard_layout_v<ibmw_reporter_v1>);
static_assert(std::is_trivial_v<ibmw_reporter_v1>);
static_assert(offsetof(ibmw_reporter_v1, abi_version) == 0);
static_assert(offsetof(ibmw_reporter_v1, struct_size) == 4);
static_assert(offsetof(ibmw_reporter_v1, owner) == 8);
static_assert(offsetof(ibmw_reporter_v1, register_slot) == 16);
static_assert(offsetof(ibmw_reporter_v1, add) == 24);
static_assert(offsetof(ibmw_reporter_v1, reserved) == 32);
static_assert(offsetof(ibmw_reporter_v1, add_signed) == 96);
static_assert(sizeof(ibmw_reporter_v1) == 104);
static_assert(std::is_standard_layout_v<ibmw_reporter_batch_v1>);
static_assert(std::is_trivial_v<ibmw_reporter_batch_v1>);
static_assert(offsetof(ibmw_reporter_batch_v1, abi_version) == 0);
static_assert(offsetof(ibmw_reporter_batch_v1, struct_size) == 4);
static_assert(offsetof(ibmw_reporter_batch_v1, owner) == 8);
static_assert(offsetof(ibmw_reporter_batch_v1, prepare) == 16);
static_assert(offsetof(ibmw_reporter_batch_v1, commit) == 24);
static_assert(offsetof(ibmw_reporter_batch_v1, abort) == 32);
static_assert(sizeof(ibmw_reporter_batch_v1) == 40);

TEST(ReporterV1Abi, GoldenLayout)
{
    EXPECT_EQ(sizeof(ibmw_reporter_string_view_v1), 16u);
    EXPECT_EQ(sizeof(ibmw_reporter_slot_descriptor_v1), 152u);
    EXPECT_EQ(offsetof(ibmw_reporter_slot_descriptor_v1, reserved), 88u);
}

TEST(ReporterV1Abi, BatchCompanionHasVersionedBoundary)
{
    EXPECT_EQ(offsetof(ibmw_reporter_batch_v1, owner), 8u);
    EXPECT_EQ(IBMW_REPORTER_BATCH_ABI_VERSION_V1, 1u);
    EXPECT_EQ(sizeof(ibmw_reporter_batch_v1), 40u);
}
