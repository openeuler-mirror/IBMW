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

#include "iceoryx_ext/iceoryx_bus.h"
#include "iceoryx_ext/iceoryx_transport_driver.h"

#include "observability/core_metrics.h"

#include <gtest/gtest.h>

namespace ibmw::extensions::iceoryx_extension {
namespace {

TEST(IceoryxProductionAbi, ReporterIndependentClassLayouts)
{
    EXPECT_EQ(sizeof(runtime::core::observability::Registry), 552U);
    EXPECT_EQ(alignof(runtime::core::observability::Registry), 8U);
    EXPECT_EQ(sizeof(IoxPublisher), 200U);
    EXPECT_EQ(alignof(IoxPublisher), 8U);
    EXPECT_EQ(sizeof(IoxSubscriptionState), 320U);
    EXPECT_EQ(alignof(IoxSubscriptionState), 8U);
    EXPECT_EQ(sizeof(IceoryxTransportDriver), 432U);
    EXPECT_EQ(alignof(IceoryxTransportDriver), 8U);
}

} // namespace
} // namespace ibmw::extensions::iceoryx_extension
