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

#include <dma_broker/internal/kernel/backend.h>
#include <gtest/gtest.h>

TEST(KernelPayloadLayout, SinglePacketMotorIsContiguous)
{
    DbFrame frame{};
    frame.packetCount = 1;
    frame.packetStride = 4096;
    frame.packetLength[0] = frame.validBytes = 160;
    EXPECT_TRUE(dma_broker::IsKernelFrameContiguous(frame));
}

TEST(KernelPayloadLayout, FullPacketsAndShortTailAreContiguous)
{
    DbFrame frame{};
    frame.packetCount = 3;
    frame.packetStride = 16384;
    frame.packetLength[0] = frame.packetLength[1] = 16384;
    frame.packetLength[2] = 64;
    frame.validBytes = 32832;
    EXPECT_TRUE(dma_broker::IsKernelFrameContiguous(frame));
    frame.validBytes++;
    EXPECT_FALSE(dma_broker::IsKernelFrameContiguous(frame));
}

TEST(KernelPayloadLayout, Profile5SlotGapsAreNotContiguous)
{
    DbFrame frame{};
    frame.packetCount = 28;
    frame.packetStride = 16384;
    for (unsigned packet = 0; packet < 28; ++packet) {
        const unsigned length = packet < 3 ? 3584 : packet < 24 ? 14336 : packet < 27 ? 8960 : 64;
        frame.packetLength[packet] = length;
        frame.validBytes += length;
    }
    EXPECT_EQ(frame.validBytes, 338752U);
    EXPECT_FALSE(dma_broker::IsKernelFrameContiguous(frame));
}

TEST(KernelPayloadLayout, InvalidCountsAndLengthsAreRejected)
{
    DbFrame frame{};
    EXPECT_FALSE(dma_broker::IsKernelFrameContiguous(frame));
    frame.packetCount = DB_MAX_PACKETS + 1;
    EXPECT_FALSE(dma_broker::IsKernelFrameContiguous(frame));
    frame.packetCount = 1;
    frame.packetStride = 4096;
    frame.packetLength[0] = frame.validBytes = 4097;
    EXPECT_FALSE(dma_broker::IsKernelFrameContiguous(frame));
}
