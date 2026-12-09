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

#include "dma_broker/internal/memory/cann/cann_hbm_payload_transfer_session.h"

#include "dma_broker/internal/memory/cann/cann_process_context.h"

#if defined(DMA_BROKER_HAS_CANN)
#include <acl/acl.h>
#endif

#include <cstdint>
#include <new>
#include <string>
#include <utility>

namespace dma_broker {
namespace {
#if defined(DMA_BROKER_HAS_CANN)
constexpr uintptr_t CANN_ASYNC_COPY_ALIGNMENT = 64U;

std::string AclFailure(const char* operation, aclError value)
{
    return std::string{operation} + " failed with aclError=" + std::to_string(value);
}

bool IsAsyncCopyAligned(const void* first, const void* second) noexcept
{
    return reinterpret_cast<uintptr_t>(first) % CANN_ASYNC_COPY_ALIGNMENT == 0U &&
           reinterpret_cast<uintptr_t>(second) % CANN_ASYNC_COPY_ALIGNMENT == 0U;
}
#endif
} // namespace

struct CannHbmPayloadTransferSession::Impl {
    std::shared_ptr<CannProcessContext> processContext;
    uint32_t deviceId{INVALID_DEVICE_ID};
    bool initialized{false};
    std::string error;
#if defined(DMA_BROKER_HAS_CANN)
    aclrtStream stream{nullptr};
    aclrtEvent event{nullptr};

    bool SynchronizeOwnWork(std::string& outputError) noexcept
    {
        if (!processContext || !processContext->Activate(outputError)) {
            return false;
        }
        aclError status = aclrtRecordEvent(event, stream);
        if (status != ACL_SUCCESS) {
            outputError = AclFailure("aclrtRecordEvent", status);
            return false;
        }
        status = aclrtSynchronizeEvent(event);
        if (status != ACL_SUCCESS) {
            outputError = AclFailure("aclrtSynchronizeEvent", status);
            return false;
        }
        return true;
    }
#endif
};

CannHbmPayloadTransferSession::CannHbmPayloadTransferSession(std::shared_ptr<CannProcessContext> processContext,
                                                             uint32_t deviceId) noexcept
    : impl_(new(std::nothrow) Impl)
{
    if (!impl_) {
        return;
    }
    impl_->processContext = std::move(processContext);
    impl_->deviceId = deviceId;
    if (!impl_->processContext || !impl_->processContext->IsReady() || impl_->processContext->DeviceId() != deviceId) {
        impl_->error = "CANN payload transfer session has no matching process context";
        return;
    }
#if defined(DMA_BROKER_HAS_CANN)
    if (!impl_->processContext->Activate(impl_->error)) {
        return;
    }
    aclError status = aclrtCreateStream(&impl_->stream);
    if (status != ACL_SUCCESS) {
        impl_->error = AclFailure("aclrtCreateStream", status);
        return;
    }
    status = aclrtCreateEvent(&impl_->event);
    if (status != ACL_SUCCESS) {
        impl_->error = AclFailure("aclrtCreateEvent", status);
        (void)aclrtDestroyStream(impl_->stream);
        impl_->stream = nullptr;
        return;
    }
    impl_->initialized = true;
#else
    m_impl->error = "CANN HBM requested, but dma_broker was built without CANN support";
#endif
}

CannHbmPayloadTransferSession::~CannHbmPayloadTransferSession() noexcept
{
    if (!impl_) {
        return;
    }
#if defined(DMA_BROKER_HAS_CANN)
    std::string ignored;
    if (impl_->processContext && impl_->processContext->Activate(ignored)) {
        if (impl_->stream) {
            (void)aclrtSynchronizeStream(impl_->stream);
        }
        if (impl_->event) {
            (void)aclrtDestroyEvent(impl_->event);
        }
        if (impl_->stream) {
            (void)aclrtDestroyStream(impl_->stream);
        }
    }
#endif
}

bool CannHbmPayloadTransferSession::IsValid() const noexcept
{
    return impl_ && impl_->initialized && impl_->error.empty();
}

const std::string& CannHbmPayloadTransferSession::Error() const noexcept
{
    static const std::string empty;
    return impl_ ? impl_->error : empty;
}

PayloadMemoryDomain CannHbmPayloadTransferSession::GetPayloadMemoryDomain() const noexcept
{
    return PayloadMemoryDomain::NPU_HBM;
}

bool CannHbmPayloadTransferSession::Write(const PayloadMemoryInfo& payloadDestination, const void* hostSource,
                                          size_t bytes, std::string& outputError) noexcept
{
    if (!IsValid() || !hostSource || !payloadDestination.HasPayloadAddress() ||
        payloadDestination.payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM ||
        payloadDestination.deviceId != impl_->deviceId || bytes > payloadDestination.capacityBytes) {
        outputError = !IsValid() && !Error().empty() ? Error() : "invalid CANN HBM host-to-payload copy";
        return false;
    }
#if defined(DMA_BROKER_HAS_CANN)
    if (!impl_->processContext->Activate(outputError)) {
        return false;
    }
    if (IsAsyncCopyAligned(payloadDestination.payloadAddress, hostSource)) {
        const aclError status =
            aclrtMemcpyAsync(payloadDestination.payloadAddress, static_cast<size_t>(payloadDestination.capacityBytes),
                             hostSource, bytes, ACL_MEMCPY_HOST_TO_DEVICE, impl_->stream);
        if (status != ACL_SUCCESS) {
            outputError = AclFailure("aclrtMemcpyAsync(H2D)", status);
            return false;
        }
        return impl_->SynchronizeOwnWork(outputError);
    }
    const aclError status =
        aclrtMemcpy(payloadDestination.payloadAddress, static_cast<size_t>(payloadDestination.capacityBytes),
                    hostSource, bytes, ACL_MEMCPY_HOST_TO_DEVICE);
    if (status != ACL_SUCCESS) {
        outputError = AclFailure("aclrtMemcpy(H2D)", status);
        return false;
    }
    return true;
#else
    outputError = "CANN support is unavailable";
    return false;
#endif
}

bool CannHbmPayloadTransferSession::Read(void* hostDestination, size_t hostCapacity,
                                         const PayloadMemoryInfo& payloadSource, size_t bytes,
                                         std::string& outputError) noexcept
{
    if (!IsValid() || !hostDestination || !payloadSource.HasPayloadAddress() ||
        payloadSource.payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM ||
        payloadSource.deviceId != impl_->deviceId || bytes > payloadSource.capacityBytes || bytes > hostCapacity) {
        outputError = !IsValid() && !Error().empty() ? Error() : "invalid CANN HBM payload-to-host copy";
        return false;
    }
#if defined(DMA_BROKER_HAS_CANN)
    if (!impl_->processContext->Activate(outputError)) {
        return false;
    }
    if (IsAsyncCopyAligned(hostDestination, payloadSource.payloadAddress)) {
        const aclError status = aclrtMemcpyAsync(hostDestination, hostCapacity, payloadSource.payloadAddress, bytes,
                                                 ACL_MEMCPY_DEVICE_TO_HOST, impl_->stream);
        if (status != ACL_SUCCESS) {
            outputError = AclFailure("aclrtMemcpyAsync(D2H)", status);
            return false;
        }
        return impl_->SynchronizeOwnWork(outputError);
    }
    const aclError status =
        aclrtMemcpy(hostDestination, hostCapacity, payloadSource.payloadAddress, bytes, ACL_MEMCPY_DEVICE_TO_HOST);
    if (status != ACL_SUCCESS) {
        outputError = AclFailure("aclrtMemcpy(D2H)", status);
        return false;
    }
    return true;
#else
    outputError = "CANN support is unavailable";
    return false;
#endif
}

} // namespace dma_broker
