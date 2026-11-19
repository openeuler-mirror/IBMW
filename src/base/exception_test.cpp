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

// API-050: MW_ASSERT/MW_ASSERT_LOC use no reserved names and accept zero or
// more format arguments.

#include "base/exception.h"

#include <gtest/gtest.h>

#include <string>

namespace ibmw::common::util {
namespace {

std::string Message(void (*fn)())
{
    try {
        fn();
    } catch (const IbmwException& e) {
        return e.what();
    }
    return "<no exception>";
}

TEST(MwAssert, FormatsWithAndWithoutArguments)
{
    EXPECT_NE(Message([] { MW_ASSERT(false, "plain"); }).find("]: plain"), std::string::npos);
    EXPECT_NE(Message([] { MW_ASSERT(1 + 1 == 3, "{}-{}", 7, "x"); }).find("]: 7-x"), std::string::npos);
    EXPECT_EQ(Message([] { MW_ASSERT(true, "unused {}", 1); }), "<no exception>");
}

TEST(MwAssert, LocVariantReportsGivenLocation)
{
    const auto msg = Message([] {
        const auto here = SourceLocation::current();
        MW_ASSERT_LOC(here, false, "loc");
    });
    EXPECT_NE(msg.find("exception_test.cpp"), std::string::npos) << msg;
    EXPECT_NE(msg.find("]: loc"), std::string::npos) << msg;
    EXPECT_NE(Message([] { MW_ASSERT_LOC(SourceLocation::current(), false, "{}", 3); }).find("]: 3"),
              std::string::npos);
}

// Names used inside the macros must not capture the caller's variables.
TEST(MwAssert, CallerVariablesAreNotShadowed)
{
    const auto msg = Message([] {
        const int mw_assert_loc = 5;
        MW_ASSERT(mw_assert_loc == 4, "value {}", mw_assert_loc);
    });
    EXPECT_NE(msg.find("]: value 5"), std::string::npos) << msg;
}

} // namespace
} // namespace ibmw::common::util
