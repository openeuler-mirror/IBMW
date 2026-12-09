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

#ifndef DMA_BROKER_INTERNAL_IPC_IPC_CLIENT_HPP
#define DMA_BROKER_INTERNAL_IPC_IPC_CLIENT_HPP

#include "dma_broker/dma_broker_types.h"

#include <string>

namespace dma_broker {
class IpcClient {
public:
    explicit IpcClient(std::string socketPath = DEFAULT_SOCKET_PATH) noexcept;

    std::string Request(const std::string& message, std::string& error) const noexcept;

private:
    std::string socketPath_;
};

// IpcConnection is a long-lived AF_UNIX socket held open for the lifetime of
// a Runtime. It exists so the broker can detect process death via POLLHUP
// (i.e. the kernel closing this fd when the owning process exits, whether
// gracefully or via SIGKILL/SIGSEGV).
//
// Unlike IpcClient, IpcConnection does not transact requests / responses —
// it sends one initial line at construction (e.g. "KEEPALIVE runtime 5 app")
// and then sits idle until the owning process dies and the kernel closes
// the fd. The broker runtime monitor reads no data from this socket; it
// only watches for hangup.
class IpcConnection {
public:
    IpcConnection(std::string socketPath, const std::string& initialLine) noexcept;
    ~IpcConnection() noexcept;

    IpcConnection(const IpcConnection&) = delete;
    IpcConnection& operator=(const IpcConnection&) = delete;
    IpcConnection(IpcConnection&&) = delete;
    IpcConnection& operator=(IpcConnection&&) = delete;

    bool IsOpen() const noexcept;
    const std::string& Error() const noexcept;

private:
    std::string socketPath_;
    int fd_{-1};
    std::string error_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_IPC_IPC_CLIENT_HPP
