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

// API-046: AsyncScope::complete() works on every executor backend without a
// macro that renames other `complete` members.

#include <gtest/gtest.h>

namespace {
// Declared before the scope header, like a type from another library.
struct Job {
    int done = 0;
    void complete() { done = 1; }
};
} // namespace

#include "cpp/co/async_scope.h"
#include "cpp/co/sync_wait.h"

namespace ibmw::co {
namespace {

TEST(AsyncScope, CompleteKeepsOtherCompleteMembers)
{
    AsyncScope scope;
    SyncWait(scope.complete());

    Job job;
    job.complete();
    EXPECT_EQ(job.done, 1);
}

} // namespace
} // namespace ibmw::co
