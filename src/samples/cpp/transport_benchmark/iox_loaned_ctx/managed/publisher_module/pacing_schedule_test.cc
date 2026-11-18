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

#include <chrono>

#include "gtest/gtest.h"
#include "pacing_schedule.h"

namespace ibmw::samples::transport_benchmark::iox_loaned_ctx {
namespace {
using Clock = std::chrono::steady_clock;

TEST(AdvancePacingDeadline, OnTimeAdvancesOnePeriod) {
  const auto origin = Clock::time_point{};
  const auto period = std::chrono::milliseconds(10);
  EXPECT_EQ(AdvancePacingDeadline<Clock>(origin, period, origin), origin + period);
}

TEST(AdvancePacingDeadline, OverrunAdvancesToFirstAbsoluteSlotAfterNow) {
  const auto origin = Clock::time_point{};
  const auto period = std::chrono::milliseconds(10);
  EXPECT_EQ(AdvancePacingDeadline<Clock>(origin + period, period,
                                         origin + std::chrono::milliseconds(35)),
            origin + std::chrono::milliseconds(40));
}

TEST(AdvancePacingDeadline, ExactBoundaryAdvancesPastBoundary) {
  const auto origin = Clock::time_point{};
  const auto period = std::chrono::milliseconds(10);
  EXPECT_EQ(AdvancePacingDeadline<Clock>(origin + period, period,
                                         origin + std::chrono::milliseconds(20)),
            origin + std::chrono::milliseconds(30));
}

TEST(AdvancePacingDeadline, DoesNotRebaseScheduleToNow) {
  const auto origin = Clock::time_point{};
  const auto period = std::chrono::milliseconds(10);
  const auto now = origin + std::chrono::milliseconds(35);
  const auto next = AdvancePacingDeadline<Clock>(origin, period, now);
  EXPECT_EQ(next, origin + std::chrono::milliseconds(40));
  EXPECT_NE(next, now + period);
}

TEST(BatchPacingPeriod, UnpacedIsZeroAndPacedIsNeverZero) {
  EXPECT_EQ(BatchPacingPeriod(0, 128), std::chrono::nanoseconds::zero());
  EXPECT_EQ(BatchPacingPeriod(UINT32_MAX, 1), std::chrono::nanoseconds(1));
}

TEST(AdvancePacingDeadline, ZeroPeriodDoesNotDivideByZero) {
  const auto now = Clock::time_point{} + std::chrono::milliseconds(5);
  EXPECT_EQ(AdvancePacingDeadline<Clock>(Clock::time_point{},
                                         Clock::duration::zero(), now),
            now);
}
}  // namespace
}  // namespace ibmw::samples::transport_benchmark::iox_loaned_ctx
