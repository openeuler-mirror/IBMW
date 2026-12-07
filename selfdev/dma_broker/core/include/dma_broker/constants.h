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

#ifndef DMA_BROKER_CONSTANTS_HPP
#define DMA_BROKER_CONSTANTS_HPP

#include <cstdint>

namespace dma_broker {
// IPC + shm paths shared by the broker daemon and its clients.
constexpr const char DEFAULT_SOCKET_PATH[] = "/tmp/dma_broker.sock";
constexpr const char DEFAULT_SHM_NAME[] = "/dma_broker_pool";

// SharedState magic / version handshake. Consumers verify both on mmap so a
// stale shm or a binary built against a different layout fails fast.
constexpr uint32_t SHARED_STATE_MAGIC = 0x444D4142U; // "DMAB"
constexpr uint32_t SHARED_STATE_VERSION = 36U;

// Compile-time fixed maxima, following iceoryx's deployment style: every
// cross-process structure is statically sized, no dynamic allocation happens
// after broker startup.
constexpr uint32_t MAX_TOPICS = 256U;
constexpr uint32_t MAX_RUNTIMES = 256U;
constexpr uint32_t MAX_NODES = 256U;
constexpr uint32_t MAX_NODES_PER_RUNTIME = 64U;
constexpr uint32_t MAX_PUBLISHERS = 1024U;
constexpr uint32_t MAX_SUBSCRIBERS = 1024U;
constexpr uint32_t MAX_SERVICES = 256U;
constexpr uint32_t MAX_CLIENTS = 256U;
constexpr uint32_t MAX_SERVERS = 256U;
constexpr uint32_t MAX_CLIENTS_PER_SERVICE = 256U;
constexpr uint32_t MAX_SUBSCRIBERS_PER_TOPIC = 256U;
constexpr uint32_t MAX_SUBSCRIBERS_PER_PUBLISHER = 256U;
constexpr uint32_t MAX_WAITSETS = 64U;
constexpr uint32_t MAX_WAITSET_ATTACHMENTS = 64U;
constexpr uint32_t MAX_POOLS = 32U;
constexpr uint32_t MAX_TOTAL_CHUNKS = 4096U;
constexpr uint32_t MAX_LOANED_CHUNKS_PER_PUBLISHER = MAX_TOTAL_CHUNKS;
constexpr uint32_t SUBSCRIBER_QUEUE_CAPACITY = 64U;
constexpr uint32_t RPC_QUEUE_CAPACITY = 64U;
constexpr uint32_t INVALID_POOL_ID = UINT32_MAX;
constexpr uint32_t INVALID_CHUNK_ID = UINT32_MAX;
constexpr uint32_t INVALID_CHUNK_MANAGEMENT_ID = UINT32_MAX;
constexpr uint32_t INVALID_RUNTIME_ID = UINT32_MAX;
constexpr uint32_t INVALID_NODE_ID = UINT32_MAX;
constexpr uint32_t INVALID_PUBLISHER_ID = UINT32_MAX;
constexpr uint32_t INVALID_PUBLISHER_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_SUBSCRIBER_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_SERVICE_ID = UINT32_MAX;
constexpr uint32_t INVALID_SERVICE_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_CLIENT_ID = UINT32_MAX;
constexpr uint32_t INVALID_CLIENT_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_SERVER_ID = UINT32_MAX;
constexpr uint32_t INVALID_SERVER_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_WAITSET_ID = UINT32_MAX;
constexpr uint32_t INVALID_WAITSET_INDEX = UINT32_MAX;
constexpr uint32_t INVALID_WAITSET_SLOT = UINT32_MAX;
constexpr uint32_t INVALID_DEVICE_ID = UINT32_MAX;

// String storage sizes (null-terminator included).
constexpr uint32_t TOPIC_NAME_LENGTH = 256U;
constexpr uint32_t POOL_NAME_LENGTH = 32U;
constexpr uint32_t PROCESS_NAME_LENGTH = 64U;
constexpr uint32_t ROS_TYPE_NAME_LENGTH = 256U;
constexpr uint32_t ROS_NODE_NAME_LENGTH = 64U;
constexpr uint32_t ROS_NAMESPACE_LENGTH = 256U;
constexpr uint32_t EVENT_NAME_LENGTH = 16U;
constexpr uint32_t ENDPOINT_GID_LENGTH = 24U;

// Per-subscriber held-chunks ceiling. The broker-wide configured default
// must be <= this constant. 32 is comfortably above any
// realistic use (typical RT algorithms need at most a handful of frames
// in flight per subscriber).
constexpr uint32_t MAX_HELD_PER_SUBSCRIBER = 32U;

} // namespace dma_broker

#endif // DMA_BROKER_CONSTANTS_HPP
