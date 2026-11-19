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

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ibmw::extensions::grpc_extension::grpc {

constexpr size_t kGrpcMessagePrefixSize = 5;
// The prefix stores the message length in 32 bits.
constexpr size_t kMaxGrpcMessageLength = UINT32_MAX;

struct GrpcMessagePrefix {
    uint8_t compression_flag;
    uint32_t message_length;
};

std::optional<GrpcMessagePrefix> ParseGrpcMessagePrefix(std::string_view message);

std::string EncodeGrpcMessagePrefix(const GrpcMessagePrefix& prefix);

} // namespace ibmw::extensions::grpc_extension::grpc
