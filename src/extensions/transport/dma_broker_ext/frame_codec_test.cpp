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

#include "dma_broker_ext/internal/frame_codec.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace ibmw::extensions::dma_broker_extension::internal {

TEST(DmaBrokerFrameCodecTest, RoundTrip)
{
    const CtxMetaKv kv{{"ibmw-pub_seq", "42"}, {"k", ""}};
    const std::string payload = "hello-payload";
    const size_t header = ComputeFrameHeaderSize("ros2", kv);
    ASSERT_EQ(header, 4u + 1 + 4 + 1 + (2 + 12 + 2 + 2) + (2 + 1 + 2 + 0));

    std::vector<uint8_t> buf(header + payload.size());
    ASSERT_EQ(EncodeFrameHeader(buf.data(), buf.size(), static_cast<uint32_t>(buf.size()), "ros2", kv), header);
    std::memcpy(buf.data() + header, payload.data(), payload.size());

    // Trailing bytes beyond pkg_size (chunk capacity) are ignored.
    buf.resize(buf.size() + 16, 0xAB);
    auto frame = DecodeFrame(buf.data(), buf.size());
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->serializationType, "ros2");
    ASSERT_EQ(frame->ctxMeta.size(), 2u);
    EXPECT_EQ(frame->ctxMeta[0].first, "ibmw-pub_seq");
    EXPECT_EQ(frame->ctxMeta[0].second, "42");
    EXPECT_EQ(frame->ctxMeta[1].first, "k");
    EXPECT_EQ(frame->ctxMeta[1].second, "");
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(frame->payload), frame->payloadSize), payload);
}

TEST(DmaBrokerFrameCodecTest, RejectsTruncatedAndOversized)
{
    const CtxMetaKv kv{{"key", "value"}};
    const size_t header = ComputeFrameHeaderSize("json", kv);
    std::vector<uint8_t> buf(header + 4);
    ASSERT_EQ(EncodeFrameHeader(buf.data(), buf.size(), static_cast<uint32_t>(buf.size()), "json", kv), header);

    EXPECT_FALSE(DecodeFrame(buf.data(), buf.size() - 1).has_value()); // pkg_size > size
    for (size_t cut = 0; cut < header; ++cut) {
        uint32_t pkg = static_cast<uint32_t>(cut);
        std::vector<uint8_t> trunc(buf.begin(), buf.begin() + header);
        std::memcpy(trunc.data(), &pkg, sizeof(pkg));
        auto frame = DecodeFrame(trunc.data(), trunc.size());
        EXPECT_FALSE(frame.has_value()) << "cut=" << cut;
    }
    EXPECT_FALSE(DecodeFrame(nullptr, 100).has_value());
}

TEST(DmaBrokerFrameCodecTest, EncodeRejectsBadInput)
{
    const std::string longType(256, 'x');
    EXPECT_EQ(ComputeFrameHeaderSize(longType, {}), 0u);
    CtxMetaKv tooMany(256, {"a", "b"});
    EXPECT_EQ(ComputeFrameHeaderSize("ros2", tooMany), 0u);
    uint8_t small[4];
    EXPECT_EQ(EncodeFrameHeader(small, sizeof(small), 100, "ros2", {}), 0u);
    uint8_t buf[64];
    EXPECT_EQ(EncodeFrameHeader(buf, sizeof(buf), 3, "ros2", {}), 0u); // total < header
}

} // namespace ibmw::extensions::dma_broker_extension::internal
