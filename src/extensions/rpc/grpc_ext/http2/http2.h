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

#include <string_view>

#include <nghttp2/nghttp2.h>

namespace ibmw::extensions::grpc_extension::http2 {

constexpr std::string_view kHeaderNameHost = ":host";
constexpr std::string_view kHeaderNameMethod = ":method";
constexpr std::string_view kHeaderNamePath = ":path";
constexpr std::string_view kHeaderNameScheme = ":scheme";
constexpr std::string_view kHeaderNameAuthority = ":authority";
constexpr std::string_view kHeaderNameStatus = ":status";

inline nghttp2_nv CreatePairWithoutCopy(std::string_view name, std::string_view value)
{
    return {.name = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(name.data())),
            .value = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(value.data())),
            .namelen = name.size(),
            .valuelen = value.size(),
            .flags = NGHTTP2_NV_FLAG_NO_COPY_NAME | NGHTTP2_NV_FLAG_NO_COPY_VALUE};
}

} // namespace ibmw::extensions::grpc_extension::http2
