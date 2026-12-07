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

#ifndef DMA_BROKER_INTERNAL_ROUDI_RUNTIME_MONITOR_HPP
#define DMA_BROKER_INTERNAL_ROUDI_RUNTIME_MONITOR_HPP

#include "dma_broker/constants.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dma_broker {
class PortRegistry;
class RuntimeRegistry;
class NodeRegistry;
class ProcessIntrospection;
class PortIntrospection;

// One row in the runtime monitor's table of monitored connections.
struct MonitoredRuntime {
    int fd{-1};
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    std::string appName;
};

// Background thread that owns long-lived AF_UNIX sockets opened by client
// runtimes (`KEEPALIVE runtime <id>`) and reclaims all ports owned by that
// runtime on disconnect (POLLHUP / POLLERR / peer close producing POLLIN+EOF).
//
// The broker accept-loop reads the KEEPALIVE preamble in the main thread,
// then hands the fd over to addRuntime(). The monitor never reads from
// these fds again — it only watches for hangup, then runs reclaim and
// closes the fd.
//
// Internal coordination uses a non-blocking pipe (pipe2(O_NONBLOCK)) as a
// poll wake-up channel: main thread writes a byte when there's a new
// runtime or a shutdown request; the monitor drains the pipe inside its
// poll loop. Blocking-pipe would deadlock the drain loop after the first
// successful read, which is the bug we fixed in Sprint 1.5.
class RuntimeMonitor {
public:
    RuntimeMonitor(RuntimeRegistry& runtimes, PortRegistry& ports, NodeRegistry& nodes,
                   ProcessIntrospection& processIntrospection, PortIntrospection& portIntrospection) noexcept;
    ~RuntimeMonitor() noexcept;

    RuntimeMonitor(const RuntimeMonitor&) = delete;
    RuntimeMonitor& operator=(const RuntimeMonitor&) = delete;
    RuntimeMonitor(RuntimeMonitor&&) = delete;
    RuntimeMonitor& operator=(RuntimeMonitor&&) = delete;

    void Start() noexcept;
    void Stop() noexcept;

    // Hand fd ownership to the runtime monitor. Safe to call from any thread.
    void AddRuntime(MonitoredRuntime runtime) noexcept;

    // For STATUS reporting — lock-free atomic read.
    uint64_t ReclaimedRuntimeCount() const noexcept;

private:
    void Wake() noexcept;
    void Run() noexcept;
    void HandleHangup(const MonitoredRuntime& runtime) noexcept;

    RuntimeRegistry& runtimes_;
    PortRegistry& ports_;
    NodeRegistry& nodes_;
    ProcessIntrospection& processIntrospection_;
    PortIntrospection& portIntrospection_;
    int wakePipe_[2]{-1, -1};
    std::thread thread_;
    std::atomic<bool> stopRequested_{false};
    std::mutex pendingMutex_;
    std::vector<MonitoredRuntime> pending_;
    std::atomic<uint64_t> reclaimedRuntimes_{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_RUNTIME_MONITOR_HPP
