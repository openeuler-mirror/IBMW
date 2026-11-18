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

#include <chrono>
#include <cerrno>
#include <cstring>
#include <cstdint>

#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "base/exception.h"
#include "extension_api/ibmw_runtime_graph.h"

namespace ibmw::runtime::core::runtime_graph {

// Runtime discovery is a Linux-local, same-effective-UID protocol. V1 uses
// owner-only registry directories and sockets. Control RPCs are newline-framed
// JSON with an exact protocol_version and a bounded size/timeout. Stream frames
// use the fixed header below followed by bounded JSON and payload bytes.
// Runtime IDs are exclusive while their PID/start-time registration is live,
// and discovery removes stale same-UID registrations.
using ibmw::extension::kRuntimeProtocolVersion;
inline constexpr uint32_t kRuntimeTapMagic = 0x49424d57;
inline constexpr size_t kRuntimeMaxControlMessage = 4 * 1024 * 1024;
inline constexpr size_t kRuntimeMaxStreamHeader = 1024 * 1024;
inline constexpr uint64_t kRuntimeMaxStreamPayload = 256ull * 1024ull * 1024ull;
inline constexpr auto kRuntimeSocketTimeout = std::chrono::seconds(5);
// A control request must arrive within this time (up to twice it for a peer
// trickling bytes): the agent serves one connection at a time.
inline constexpr auto kRuntimeRequestTimeout = std::chrono::seconds(1);
// Another process holds a Runtime ID lock only to check and update its files.
inline constexpr auto kRuntimeIdLockTimeout = std::chrono::seconds(2);

struct RuntimeStreamHeader {
  uint32_t magic;
  uint32_t protocol_version;
  uint32_t json_size;
  uint32_t reserved;
  uint64_t payload_size;
};
static_assert(sizeof(RuntimeStreamHeader) == 24);

inline void ConfigureRuntimeSocket(
    int fd, std::chrono::seconds receive_timeout = kRuntimeSocketTimeout) {
  const timeval timeout{
      .tv_sec = static_cast<time_t>(
          std::chrono::duration_cast<std::chrono::seconds>(
              kRuntimeSocketTimeout).count()),
      .tv_usec = 0};
  const timeval receive{.tv_sec = static_cast<time_t>(receive_timeout.count()), .tv_usec = 0};
  MW_ASSERT(
      ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receive, sizeof(receive)) == 0 &&
          ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                       sizeof(timeout)) == 0,
      "Cannot configure Runtime IPC socket timeout: {}.",
      std::strerror(errno));
}

inline void RequireSameUid(int fd) {
#ifdef SO_PEERCRED
  struct ucred peer{};
  socklen_t length = sizeof(peer);
  MW_ASSERT(
      ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0,
      "Cannot inspect Runtime IPC peer credentials: {}.", std::strerror(errno));
  MW_ASSERT(
      peer.uid == ::geteuid(), "Runtime IPC peer UID {} differs from server UID {}.",
      static_cast<unsigned long>(peer.uid), static_cast<unsigned long>(::geteuid()));
#else
  static_cast<void>(fd);
#endif
}

}  // namespace ibmw::runtime::core::runtime_graph
