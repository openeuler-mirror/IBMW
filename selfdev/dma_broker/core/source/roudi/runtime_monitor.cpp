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

#include "dma_broker/internal/roudi/runtime_monitor.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "dma_broker/internal/roudi/runtime_registry.h"
#include "dma_broker/internal/roudi/node_registry.h"
#include "dma_broker/internal/roudi/introspection/process_introspection.h"
#include "dma_broker/internal/roudi/introspection/port_introspection.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <utility>

namespace dma_broker {
RuntimeMonitor::RuntimeMonitor(RuntimeRegistry& runtimes, PortRegistry& ports, NodeRegistry& nodes,
                               ProcessIntrospection& processIntrospection,
                               PortIntrospection& portIntrospection) noexcept
    : runtimes_(runtimes),
      ports_(ports),
      nodes_(nodes),
      processIntrospection_(processIntrospection),
      portIntrospection_(portIntrospection)
{
    // Both pipe ends non-blocking so the monitor can drain in a tight
    // loop without blocking on a depleted read (we rely on poll() for the
    // wait). pipe2 with O_NONBLOCK | O_CLOEXEC is the atomic form and
    // also keeps the fds from leaking through any future fork/exec.
    if (::pipe2(wakePipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
        std::cerr << "runtime-monitor: pipe2() failed: " << std::strerror(errno) << "\n";
        wakePipe_[0] = -1;
        wakePipe_[1] = -1;
    }
}

RuntimeMonitor::~RuntimeMonitor() noexcept
{
    Stop();
    if (wakePipe_[0] >= 0) {
        ::close(wakePipe_[0]);
    }
    if (wakePipe_[1] >= 0) {
        ::close(wakePipe_[1]);
    }
}

void RuntimeMonitor::Start() noexcept
{
    if (wakePipe_[0] < 0) {
        std::cerr << "runtime-monitor: not starting (pipe init failed)\n";
        return;
    }
    thread_ = std::thread([this]() { Run(); });
}

void RuntimeMonitor::Stop() noexcept
{
    if (stopRequested_.exchange(true)) {
        return;
    }
    Wake();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void RuntimeMonitor::AddRuntime(MonitoredRuntime runtime) noexcept
{
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        pending_.push_back(std::move(runtime));
    }
    Wake();
}

uint64_t RuntimeMonitor::ReclaimedRuntimeCount() const noexcept
{
    return reclaimedRuntimes_.load(std::memory_order_relaxed);
}

void RuntimeMonitor::Wake() noexcept
{
    if (wakePipe_[1] < 0) {
        return;
    }
    const char byte = 0;
    const ssize_t rc = ::write(wakePipe_[1], &byte, 1);
    (void)rc;
}

void RuntimeMonitor::Run() noexcept
{
    std::vector<pollfd> polls;
    std::vector<MonitoredRuntime> runtimes;
    polls.push_back(pollfd{wakePipe_[0], POLLIN, 0});

    while (!stopRequested_.load(std::memory_order_acquire)) {
        const int rc = ::poll(polls.data(), polls.size(), 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "runtime-monitor: poll() failed: " << std::strerror(errno) << "\n";
            break;
        }

        // 1. Drain wake pipe, ingest new runtimes.
        if (polls[0].revents & POLLIN) {
            char buf[64];
            while (::read(wakePipe_[0], buf, sizeof(buf)) > 0) {
                // discard
            }
            std::vector<MonitoredRuntime> incoming;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                incoming.swap(pending_);
            }
            for (auto& c : incoming) {
                // events=POLLIN is enough: peer close generates POLLIN+POLLHUP
                // (read would return 0 EOF). Without POLLIN in events, glibc's
                // poll on AF_UNIX SOCK_STREAM does NOT always wake on a bare
                // POLLHUP — relying on `events=0` proved unreliable in early
                // Sprint 1.5 debugging.
                polls.push_back(pollfd{c.fd, POLLIN, 0});
                runtimes.push_back(std::move(c));
            }
        }

        // 2. Scan runtime fds for hangup, walking back-to-front so that we
        //    can swap-remove without invalidating later indices. Any of
        //    POLLHUP/POLLERR/POLLNVAL/POLLIN on a keepalive fd means the
        //    peer is gone (keepalive peers never send data after the
        //    initial line).
        for (size_t i = polls.size(); i > 1U; --i) {
            const size_t idx = i - 1U;
            const auto& pfd = polls[idx];
            if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL | POLLIN)) {
                HandleHangup(runtimes[idx - 1U]);
                ::close(pfd.fd);
                polls.erase(polls.begin() + static_cast<long>(idx));
                runtimes.erase(runtimes.begin() + static_cast<long>(idx - 1U));
            }
        }
    }

    // Shutdown: close all runtime fds (no reclaim — the daemon is going
    // away, the shm segment will be unlinked).
    for (size_t i = 1U; i < polls.size(); ++i) {
        ::close(polls[i].fd);
    }
}

void RuntimeMonitor::HandleHangup(const MonitoredRuntime& runtime) noexcept
{
    const auto appName = runtimes_.UnregisterRuntime(runtime.runtimeId);
    const uint32_t freed = ports_.ReclaimRuntime(runtime.runtimeId);
    (void)nodes_.ReclaimRuntime(runtime.runtimeId);
    (void)portIntrospection_.RemoveRuntime(runtime.runtimeId);
    processIntrospection_.RemoveProcess(runtime.runtimeId);
    std::cerr << "[runtime-monitor] reclaimed runtime_id=" << runtime.runtimeId
              << " app=" << (appName.empty() ? runtime.appName : appName) << " chunks_freed=" << freed << "\n";
    reclaimedRuntimes_.fetch_add(1U, std::memory_order_relaxed);
}

} // namespace dma_broker
