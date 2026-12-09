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

#ifndef DMA_BROKER_POPO_SERVER_HPP
#define DMA_BROKER_POPO_SERVER_HPP

#include "dma_broker/popo/rpc_types.h"
#include "dma_broker/runtime/runtime.h"

#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

class Server {
public:
    explicit Server(const RegistrationResult& registration) noexcept;
    ~Server() noexcept;

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    Server(Server&&) noexcept;
    Server& operator=(Server&&) noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    RpcTakeResult TryTakeRequest() noexcept;
    bool ReleaseRequest(const ChunkRef& ref) noexcept;
    RpcSendError SendResponse(const RpcRequestId& requestId, const void* payload, uint32_t payloadSize) noexcept;
    bool HasRequest() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_SERVER_HPP
