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

#include "dma_broker/internal/memory/cann/cann_process_context.h"

#if defined(DMA_BROKER_HAS_CANN)
#include <acl/acl.h>
#endif

#include <new>
#include <string>

namespace dma_broker {
namespace {
#if defined(DMA_BROKER_HAS_CANN)
std::string AclFailure(const char* operation, aclError value)
{
    return std::string{operation} + " failed with aclError=" + std::to_string(value);
}
#endif
} // namespace

struct CannProcessContext::Impl {
    bool aclInitialized{false};
    bool initialized{false};
    bool borrowed{false};
    uint32_t deviceId{INVALID_DEVICE_ID};
#if defined(DMA_BROKER_HAS_CANN)
    aclrtContext context{nullptr};
#endif
};

CannProcessContext::CannProcessContext() noexcept : impl_(new(std::nothrow) Impl) {}

CannProcessContext::~CannProcessContext() noexcept
{
    if (!impl_) {
        return;
    }
#if defined(DMA_BROKER_HAS_CANN)
    if (impl_->initialized && !impl_->borrowed) {
        (void)aclrtSetCurrentContext(impl_->context);
        (void)aclrtDestroyContext(impl_->context);
        (void)aclrtResetDevice(static_cast<int32_t>(impl_->deviceId));
    }
    if (impl_->aclInitialized) {
        (void)aclFinalize();
    }
#endif
}

bool CannProcessContext::Initialize(uint32_t deviceId, std::string& error) noexcept
{
    if (!impl_) {
        error = "failed to allocate CANN process context state";
        return false;
    }
    if (impl_->initialized) {
        if (impl_->deviceId != deviceId) {
            error = "one CANN process context cannot manage multiple devices";
            return false;
        }
        return Activate(error);
    }
#if defined(DMA_BROKER_HAS_CANN)
    // A tensor runtime may already own the current context and device lifetime.
    aclrtContext current = nullptr;
    int32_t currentDevice = -1;
    if (aclrtGetCurrentContext(&current) == ACL_SUCCESS && current != nullptr) {
        if (aclrtGetDevice(&currentDevice) != ACL_SUCCESS || currentDevice != static_cast<int32_t>(deviceId)) {
            error = "existing CANN context belongs to a different device";
            return false;
        }
        impl_->context = current;
        impl_->deviceId = deviceId;
        impl_->borrowed = true;
        impl_->initialized = true;
        return true;
    }
    aclError status = aclInit(nullptr);
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclInit", status);
        return false;
    }
    impl_->aclInitialized = true;

    status = aclrtSetDevice(static_cast<int32_t>(deviceId));
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclrtSetDevice", status);
        return false;
    }
    status = aclrtCreateContext(&impl_->context, static_cast<int32_t>(deviceId));
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclrtCreateContext", status);
        return false;
    }
    impl_->deviceId = deviceId;
    impl_->initialized = true;
    return Activate(error);
#else
    (void)deviceId;
    error = "CANN HBM requested, but dma_broker was built without CANN support";
    return false;
#endif
}

bool CannProcessContext::IsReady() const noexcept
{
    return impl_ && impl_->initialized;
}

uint32_t CannProcessContext::DeviceId() const noexcept
{
    return IsReady() ? impl_->deviceId : INVALID_DEVICE_ID;
}

bool CannProcessContext::Activate(std::string& error) noexcept
{
    if (!IsReady()) {
        error = "CANN process context is not initialized";
        return false;
    }
#if defined(DMA_BROKER_HAS_CANN)
    const aclError status = aclrtSetCurrentContext(impl_->context);
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclrtSetCurrentContext", status);
        return false;
    }
    return true;
#else
    error = "CANN support is unavailable";
    return false;
#endif
}

bool CannProcessContext::ImporterProcessId(int32_t& pid, std::string& error) noexcept
{
    pid = 0;
    if (!Activate(error)) {
        return false;
    }
#if defined(DMA_BROKER_HAS_CANN)
    const aclError status = aclrtDeviceGetBareTgid(&pid);
    if (status != ACL_SUCCESS || pid <= 0) {
        error = status == ACL_SUCCESS ? "aclrtDeviceGetBareTgid returned an invalid pid"
                                      : AclFailure("aclrtDeviceGetBareTgid", status);
        pid = 0;
        return false;
    }
    return true;
#else
    error = "CANN support is unavailable";
    return false;
#endif
}

bool CannProcessContext::ImportPool(const PayloadPoolAccess& access, void*& deviceBase, std::string& error) noexcept
{
    deviceBase = nullptr;
    if (access.hasError || access.accessToken.empty() ||
        access.descriptor.payloadMemoryDomain != PayloadMemoryDomain::NPU_HBM ||
        access.descriptor.sharingMethod != PayloadMemorySharingMethod::CANN_IPC ||
        access.descriptor.deviceId != DeviceId() || !Activate(error)) {
        if (error.empty()) {
            error = access.hasError && !access.error.empty() ? access.error : "invalid CANN HBM pool access";
        }
        return false;
    }
#if defined(DMA_BROKER_HAS_CANN)
    const aclError status =
        aclrtIpcMemImportByKey(&deviceBase, access.accessToken.c_str(), ACL_RT_IPC_MEM_IMPORT_FLAG_DEFAULT);
    if (status != ACL_SUCCESS) {
        error = AclFailure("aclrtIpcMemImportByKey", status);
        deviceBase = nullptr;
        return false;
    }
    return true;
#else
    error = "CANN support is unavailable";
    return false;
#endif
}

void CannProcessContext::CloseImportedPool(const PayloadPoolAccess& access, void* deviceBase) noexcept
{
    std::string ignored;
    if (!IsReady() || !Activate(ignored)) {
        return;
    }
#if defined(DMA_BROKER_HAS_CANN)
    if (!access.accessToken.empty()) {
        (void)aclrtIpcMemClose(access.accessToken.c_str());
    }
    if (deviceBase) {
        (void)aclrtFree(deviceBase);
    }
#else
    (void)access;
    (void)deviceBase;
#endif
}

} // namespace dma_broker
