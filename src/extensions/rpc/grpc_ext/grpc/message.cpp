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

#include "grpc_ext/grpc/message.h"

#include <string>

namespace ibmw::extensions::grpc_extension::grpc {

std::optional<GrpcMessagePrefix> ParseGrpcMessagePrefix(std::string_view message)
{
    if (message.size() < kGrpcMessagePrefixSize) {
        return std::nullopt;
    }
    auto compressionFlag = message[0];
    auto messageLength = (static_cast<uint32_t>(static_cast<unsigned char>(message[1])) << 24) |
                         (static_cast<uint32_t>(static_cast<unsigned char>(message[2])) << 16) |
                         (static_cast<uint32_t>(static_cast<unsigned char>(message[3])) << 8) |
                         static_cast<uint32_t>(static_cast<unsigned char>(message[4]));

    return GrpcMessagePrefix{
        .compression_flag = static_cast<uint8_t>(compressionFlag),
        .message_length = static_cast<uint32_t>(messageLength),
    };
}

std::string EncodeGrpcMessagePrefix(const GrpcMessagePrefix& prefix)
{
    // Byte 0 is the compression flag, bytes 1..4 the big-endian message length.
    constexpr size_t lengthOffset = 1;
    constexpr size_t lengthBytes = kGrpcMessagePrefixSize - lengthOffset;
    constexpr unsigned bitsPerByte = 8;
    constexpr uint32_t byteMask = 0xFF;
    auto result = std::string(kGrpcMessagePrefixSize, 0);
    result[0] = static_cast<char>(prefix.compression_flag);
    for (size_t index = 0; index < lengthBytes; ++index) {
        const auto shift = static_cast<unsigned>((lengthBytes - 1 - index) * bitsPerByte);
        result[lengthOffset + index] = static_cast<char>((prefix.message_length >> shift) & byteMask);
    }
    return result;
}

} // namespace ibmw::extensions::grpc_extension::grpc
