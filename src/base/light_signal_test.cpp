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

// Included first: the header must compile on its own (API-052).
#include "base/light_signal.h"

#include <gtest/gtest.h>

#include <thread>

namespace ibmw::common::util {
namespace {

using namespace std::chrono_literals;

TEST(LightSignalTest, NotifyReleasesWaitersUntilReset)
{
    LightSignal signal;
    EXPECT_FALSE(signal.WaitFor(1ms));

    std::thread waiter([&signal] { signal.Wait(); });
    signal.Notify();
    waiter.join();
    EXPECT_TRUE(signal.WaitFor(0ms)); // stays set for later waiters

    signal.Reset();
    EXPECT_FALSE(signal.WaitFor(1ms));
}

} // namespace
} // namespace ibmw::common::util
