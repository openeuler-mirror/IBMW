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

#ifndef DMA_BROKER_INTERNAL_MEMORY_CANN_PROCESS_CONTEXT_HPP
#define DMA_BROKER_INTERNAL_MEMORY_CANN_PROCESS_CONTEXT_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"

#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

// Process-local CANN device context shared by mappings and endpoint sessions.
// It owns no Publisher/Subscriber stream or event state.
class CannProcessContext {
public:
    CannProcessContext() noexcept;
    ~CannProcessContext() noexcept;

    CannProcessContext(const CannProcessContext&) = delete;
    CannProcessContext& operator=(const CannProcessContext&) = delete;

    bool Initialize(uint32_t deviceId, std::string& error) noexcept;
    bool IsReady() const noexcept;
    uint32_t DeviceId() const noexcept;
    bool Activate(std::string& error) noexcept;
    bool ImporterProcessId(int32_t& pid, std::string& error) noexcept;
    bool ImportPool(const PayloadPoolAccess& access, void*& deviceBase, std::string& error) noexcept;
    void CloseImportedPool(const PayloadPoolAccess& access, void* deviceBase) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEMORY_CANN_PROCESS_CONTEXT_HPP
