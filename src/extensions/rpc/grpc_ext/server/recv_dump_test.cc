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

#include <cstdint>
#include <string>
#include <vector>

#include "grpc_ext/server/recv_dump.h"

namespace ibmw::extensions::grpc_extension::server {
namespace {

// EXT-010: same layout as before (hex row, then printable row), limited to
// the first bytes.
TEST(RecvDumpTest, HexAndPrintableRows)
{
    const uint8_t data[] = {'P', 'R', 0x00, 0xff, ' '};
    EXPECT_EQ(FormatRecvDump(data, sizeof(data)), "50 52 00 ff 20 \nP  R  .  .     ");
}

TEST(RecvDumpTest, LongPayloadIsTruncated)
{
    const std::vector<uint8_t> data(1000, 'a');
    const std::string dump = FormatRecvDump(data.data(), data.size(), 4);
    EXPECT_EQ(dump, "61 61 61 61 \na  a  a  a  \n... 996 more bytes");
}

TEST(RecvDumpTest, EmptyPayload)
{
    EXPECT_EQ(FormatRecvDump(nullptr, 0), "\n");
}

} // namespace
} // namespace ibmw::extensions::grpc_extension::server
