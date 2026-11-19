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

#include <gtest/gtest.h>

#include <string>
#include <thread>

#include "base/block_queue.h"

namespace ibmw::common::util {
namespace {

// API-044: items queued before Stop() are drained, then Dequeue throws.
TEST(BlockQueueTest, StopDrainsQueuedItems)
{
    BlockQueue<std::string> queue;
    queue.Enqueue("a");
    queue.Enqueue(std::string("b"));
    queue.Stop();
    EXPECT_THROW(queue.Enqueue("c"), BlockQueueStoppedException);
    EXPECT_EQ(queue.Dequeue(), "a");
    EXPECT_EQ(queue.TryDequeue(), "b");
    EXPECT_EQ(queue.TryDequeue(), std::nullopt);
    EXPECT_THROW(queue.Dequeue(), BlockQueueStoppedException);
}

TEST(BlockQueueTest, StopWakesBlockedConsumer)
{
    BlockQueue<int> queue;
    std::thread consumer([&queue] { EXPECT_THROW(queue.Dequeue(), BlockQueueStoppedException); });
    queue.Stop();
    consumer.join();
}

} // namespace
} // namespace ibmw::common::util
