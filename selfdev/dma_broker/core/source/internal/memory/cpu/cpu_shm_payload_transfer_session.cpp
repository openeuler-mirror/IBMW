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

#include "dma_broker/internal/memory/cpu/cpu_shm_payload_transfer_session.h"

#include <cstring>

namespace dma_broker {

bool CpuShmPayloadTransferSession::IsValid() const noexcept
{
    return true;
}

const std::string& CpuShmPayloadTransferSession::Error() const noexcept
{
    static const std::string empty;
    return empty;
}

PayloadMemoryDomain CpuShmPayloadTransferSession::GetPayloadMemoryDomain() const noexcept
{
    return PayloadMemoryDomain::CPU_SHM;
}

bool CpuShmPayloadTransferSession::Write(const PayloadMemoryInfo& payloadDestination, const void* hostSource,
                                         size_t bytes, std::string& error) noexcept
{
    if (!hostSource || !payloadDestination.CanCpuAccessDirectly() || bytes > payloadDestination.capacityBytes) {
        error = "invalid CPU SHM host-to-payload copy";
        return false;
    }
    std::memcpy(payloadDestination.payloadAddress, hostSource, bytes);
    return true;
}

bool CpuShmPayloadTransferSession::Read(void* hostDestination, size_t hostCapacity,
                                        const PayloadMemoryInfo& payloadSource, size_t bytes,
                                        std::string& error) noexcept
{
    if (!hostDestination || !payloadSource.CanCpuAccessDirectly() || bytes > payloadSource.capacityBytes ||
        bytes > hostCapacity) {
        error = "invalid CPU SHM payload-to-host copy";
        return false;
    }
    std::memcpy(hostDestination, payloadSource.payloadAddress, bytes);
    return true;
}

} // namespace dma_broker
