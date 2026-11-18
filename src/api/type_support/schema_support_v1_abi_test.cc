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

#include "c/util/schema_support_base.h"

#include <cstddef>
#include <type_traits>

#include <gtest/gtest.h>

static_assert(std::is_standard_layout_v<ibmw_schema_support_v1_t>);
static_assert(std::is_trivial_v<ibmw_schema_support_v1_t>);
static_assert(offsetof(ibmw_schema_support_v1_t, abi_version) == 0);
static_assert(offsetof(ibmw_schema_support_v1_t, struct_size) == 4);
static_assert(offsetof(ibmw_schema_support_v1_t, type_name) == 8);
static_assert(offsetof(ibmw_schema_support_v1_t, reserved) == 104);
static_assert(sizeof(ibmw_schema_support_v1_t) == 168);
static_assert(IBMW_SCHEMA_SUPPORT_V1_REQUIRED_SIZE ==
              offsetof(ibmw_schema_support_v1_t, reserved));

static_assert(std::is_standard_layout_v<ibmw_schema_support_package_v1_t>);
static_assert(std::is_trivial_v<ibmw_schema_support_package_v1_t>);
static_assert(offsetof(ibmw_schema_support_package_v1_t, abi_version) == 0);
static_assert(offsetof(ibmw_schema_support_package_v1_t, struct_size) == 4);
static_assert(offsetof(ibmw_schema_support_package_v1_t, entry_count) == 8);
static_assert(IBMW_SCHEMA_SUPPORT_PACKAGE_V1_REQUIRED_SIZE ==
              offsetof(ibmw_schema_support_package_v1_t, reserved));

TEST(SchemaSupportV1Abi, GoldenLayout) {
  EXPECT_EQ(sizeof(ibmw_string_view_t), 16U);
  EXPECT_EQ(offsetof(ibmw_schema_support_package_v1_t, entries), 16U);
  EXPECT_EQ(offsetof(ibmw_schema_support_package_v1_t, reserved), 24U);
  EXPECT_EQ(sizeof(ibmw_schema_support_package_v1_t), 88U);
  EXPECT_EQ(IBMW_SCHEMA_SUPPORT_V1_PREFIX_SIZE, 8U);
}
