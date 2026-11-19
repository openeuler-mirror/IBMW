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

#include "engine/service/inprocess_service.h"

#include <optional>

#include "engine/service/service_driver_tools.h"
#include "base/string_util.h"
#include "base/url_parser.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::service::InProcessServiceDriver::Options> {
    using Options = ibmw::runtime::core::service::InProcessServiceDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["timeout_executor"] = rhs.timeout_executor;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["timeout_executor"]) {
            rhs.timeout_executor = node["timeout_executor"].as<std::string>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::service {

void InProcessServiceDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Local service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    cb_ctx_ptr_ = std::make_shared<CallbackContext>();
    cb_ctx_ptr_->logger_ptr = logger_ptr_;

    if (!options_.timeout_executor.empty()) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

        auto timeoutExecutor = get_executor_func_(options_.timeout_executor);

        MW_REQUIRE(timeoutExecutor, "Get timeout executor '{}' failed.", options_.timeout_executor);

        cb_ctx_ptr_->client_tool.RegisterTimeoutExecutor(timeoutExecutor);
        cb_ctx_ptr_->client_tool.RegisterTimeoutHandle([](std::shared_ptr<ServiceMessageFrame>&& clientCallWrapperPtr) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });

        MW_TRACE("Local service driver enable the timeout function, use '{}' as timeout executor.",
                 options_.timeout_executor);
    } else {
        // Without a timeout executor a pending call is only completed by the
        // server's answer: a server that never answers keeps the caller waiting.
        MW_WARN("Local service driver has no 'timeout_executor': RPC timeouts are not enforced.");
    }

    optionsNode = options_;
}

void InProcessServiceDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void InProcessServiceDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    service_func_register_index_.clear();

    // cb_ctx_ptr_ is deliberately kept until the driver is destroyed: a Call
    // racing with Shutdown may still read it. Pending callbacks hold their own
    // reference, so late answers stay safe after the driver is gone.

    get_executor_func_ = nullptr;
}

bool InProcessServiceDriver::RegisterServiceFunc(const ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = serviceFuncWrapper.info;

        service_func_register_index_[info.func_name][info.pkg_path].emplace(info.module_name);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool InProcessServiceDriver::RegisterClientFunc(const ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

std::optional<uint32_t> InProcessServiceDriver::ResolveServiceTarget(const ServiceMessageFrame& clientCall,
                                                                     std::string_view& servicePkgPath,
                                                                     std::string_view& serviceModuleName)
{
    auto toAddr = clientCall.ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_TO_ADDR);

    // url: local://rpc/func_name?pkg_path=xxxx&module_name=yyyy
    if (!toAddr.empty()) {
        namespace util = ibmw::common::util;
        auto url = util::ParseUrl<std::string_view>(toAddr);
        if (url) {
            if (url->protocol != Name()) [[unlikely]] {
                MW_WARN("Invalid addr: {}", toAddr);
                return IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR;
            }
            servicePkgPath = util::GetValueFromStrKV(url->query, "pkg_path");
            serviceModuleName = util::GetValueFromStrKV(url->query, "module_name");
        }
    }

    const auto& clientInfo = clientCall.info;

    // Find qualified conditions in the local service catalog
    auto serviceFuncRegisterIndexFindFuncItr = service_func_register_index_.find(clientInfo.func_name);
    if (serviceFuncRegisterIndexFindFuncItr == service_func_register_index_.end()) [[unlikely]] {
        MW_ERROR("Service func '{}' is not registered in local service driver.", clientInfo.func_name);
        return IBMW_RPC_STATUS_SVR_NOT_FOUND;
    }

    if (servicePkgPath.empty()) {
        return SelectServiceModule(serviceFuncRegisterIndexFindFuncItr->second, clientInfo.func_name, toAddr,
                                   servicePkgPath, serviceModuleName);
    }
    return CheckServicePkg(serviceFuncRegisterIndexFindFuncItr->second, clientInfo.func_name, toAddr, servicePkgPath,
                           serviceModuleName);
}

std::optional<uint32_t> InProcessServiceDriver::SelectServiceModule(const ServiceFuncIndexMap::mapped_type& pkgIndex,
                                                                    std::string_view funcName, std::string_view toAddr,
                                                                    std::string_view& servicePkgPath,
                                                                    std::string_view& serviceModuleName)
{
    if (serviceModuleName.empty()) {
        // Neither pkg nor module were specified, just find the first one
        auto serviceFuncRegisterIndexFindPkgItr = pkgIndex.begin();

        servicePkgPath = serviceFuncRegisterIndexFindPkgItr->first;
        serviceModuleName = *(serviceFuncRegisterIndexFindPkgItr->second.begin());
        return std::nullopt;
    }
    // pkg is not specified, but module is specified. Iterate through all pkgs and find the first module
    // that meets the criteria
    for (const auto& itr : pkgIndex) {
        if (itr.second.find(serviceModuleName) != itr.second.end()) {
            servicePkgPath = itr.first;
            break;
        }
    }
    if (servicePkgPath.empty()) {
        MW_WARN("Can not find service func '{}' in module '{}'. Addr: {}", funcName, serviceModuleName, toAddr);
        return IBMW_RPC_STATUS_CLI_INVALID_ADDR;
    }
    return std::nullopt;
}

std::optional<uint32_t> InProcessServiceDriver::CheckServicePkg(const ServiceFuncIndexMap::mapped_type& pkgIndex,
                                                                std::string_view funcName, std::string_view toAddr,
                                                                std::string_view servicePkgPath,
                                                                std::string_view& serviceModuleName)
{
    auto serviceFuncRegisterIndexFindPkgItr = pkgIndex.find(servicePkgPath);

    if (serviceFuncRegisterIndexFindPkgItr == pkgIndex.end()) {
        MW_WARN("Can not find service func '{}' in pkg '{}'. Addr: {}", funcName, servicePkgPath, toAddr);
        return IBMW_RPC_STATUS_CLI_INVALID_ADDR;
    }

    if (serviceModuleName.empty()) {
        serviceModuleName = *(serviceFuncRegisterIndexFindPkgItr->second.begin());
        return std::nullopt;
    }
    auto serviceFuncRegisterIndexFindModuleItr = serviceFuncRegisterIndexFindPkgItr->second.find(serviceModuleName);

    if (serviceFuncRegisterIndexFindModuleItr == serviceFuncRegisterIndexFindPkgItr->second.end()) {
        MW_WARN("Can not find service func '{}' in pkg '{}' module '{}'. Addr: {}", funcName, servicePkgPath,
                serviceModuleName, toAddr);
        return IBMW_RPC_STATUS_CLI_INVALID_ADDR;
    }
    return std::nullopt;
}

const ServiceFuncWrapper* InProcessServiceDriver::FindServiceFunc(std::string_view funcName,
                                                                  std::string_view servicePkgPath,
                                                                  std::string_view serviceModuleName) const
{
    MW_TRACE("Invoke service func '{}' in pkg '{}' module '{}'.", funcName, servicePkgPath, serviceModuleName);

    // Find a registered service method
    const auto* serviceFuncWrapperPtr =
        service_catalog_ptr_->GetServiceFuncWrapperPtr(funcName, servicePkgPath, serviceModuleName);

    if (serviceFuncWrapperPtr == nullptr) [[unlikely]] {
        MW_WARN("Can not find service func '{}' in pkg '{}' module '{}'", funcName, servicePkgPath, serviceModuleName);
    }
    return serviceFuncWrapperPtr;
}

std::shared_ptr<ServiceMessageFrame> InProcessServiceDriver::CreateServerFrame(
    const ServiceFuncWrapper& serviceFuncWrapper, const ServiceMessageFrame& clientCall,
    std::shared_ptr<ibmw::rpc::Context>& ctxPtr)
{
    const auto& clientInfo = clientCall.info;

    // Create a service invoke wrapper
    auto serviceInvokeWrapperPtr =
        std::make_shared<ServiceMessageFrame>(ServiceMessageFrame{.info = serviceFuncWrapper.info});
    const auto& serviceInfo = serviceInvokeWrapperPtr->info;

    // Create service ctx
    ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
    serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

    ctxPtr->SetTimeout(clientCall.ctx_ref.Timeout());

    std::vector<std::pair<std::string, std::string>> metaSnapshot;
    for (const auto& item : clientCall.ctx_ref.GetMetaKeys()) {
        metaSnapshot.emplace_back(item, clientCall.ctx_ref.GetMetaValue(item));
    }
    for (const auto& [key, value] : metaSnapshot) {
        ctxPtr->SetMetaValue(key, value);
    }

    ctxPtr->SetFunctionName(serviceInfo.func_name);
    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, Name());
    ctxPtr->SetMetaValue("ibmw-from_pkg", clientInfo.pkg_path);
    ctxPtr->SetMetaValue("ibmw-from_module", clientInfo.module_name);
    return serviceInvokeWrapperPtr;
}

bool InProcessServiceDriver::RecordCall(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                                        std::optional<uint32_t>& recordedReqId)
{
    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
    uint32_t curReqId = req_id_++;
    auto recordPtr = clientCallWrapperPtr;

    auto& clientTool = cb_ctx_ptr_->client_tool;
    bool ret = clientTool.Record(curReqId, timeout, std::move(recordPtr));
    if (!ret) [[unlikely]] {
        ret = clientTool.RetryRecord(curReqId, timeout, clientCallWrapperPtr, [this] { return req_id_++; });
    }
    if (!ret) [[unlikely]] {
        // It is unlikely to appear generally
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return false;
    }
    recordedReqId = curReqId;
    return true;
}

void InProcessServiceDriver::InvokeDirect(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                                          const ServiceFuncWrapper& serviceFuncWrapper,
                                          const std::shared_ptr<ServiceMessageFrame>& serviceInvokeWrapperPtr,
                                          const std::shared_ptr<ibmw::rpc::Context>& ctxPtr,
                                          std::optional<uint32_t>& recordedReqId)
{
    serviceInvokeWrapperPtr->req_ptr = clientCallWrapperPtr->req_ptr;
    serviceInvokeWrapperPtr->rsp_ptr = clientCallWrapperPtr->rsp_ptr;

    // Record the request; it is timeout-protected only when a
    // timeout_executor is configured (see Initialize()).
    if (!RecordCall(clientCallWrapperPtr, recordedReqId)) [[unlikely]] {
        return;
    }
    const uint32_t curReqId = *recordedReqId;

    // Note: ctx_ptr is captured for lifetime — the server may access the
    // context asynchronously.  service_invoke_wrapper_ptr is NOT captured
    // to avoid a shared_ptr circular reference (the server holds it alive
    // via the shared_ptr passed to service_func).
    serviceInvokeWrapperPtr->callback = [cbCtxPtr{cb_ctx_ptr_}, ctxPtr, curReqId](ibmw::rpc::Status status) {
        cbCtxPtr->OnDirectResult(curReqId, status);
    };

    serviceFuncWrapper.service_func(serviceInvokeWrapperPtr);
}

std::optional<uint32_t> InProcessServiceDriver::InvokeSerialized(
    const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr, const ServiceFuncWrapper& serviceFuncWrapper,
    const std::shared_ptr<ServiceMessageFrame>& serviceInvokeWrapperPtr,
    const std::shared_ptr<ibmw::rpc::Context>& ctxPtr, std::optional<uint32_t>& recordedReqId)
{
    // Record request
    if (!RecordCall(clientCallWrapperPtr, recordedReqId)) [[unlikely]] {
        return std::nullopt;
    }
    const uint32_t curReqId = *recordedReqId;
    const auto& clientInfo = clientCallWrapperPtr->info;
    const auto& serviceInfo = serviceInvokeWrapperPtr->info;

    // client req serialization
    std::string serializationType(clientCallWrapperPtr->ctx_ref.GetSerializationType());

    auto bufferArrayViewPtr = TrySerializeReqWithCache(*clientCallWrapperPtr, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        // Serialization failed
        MW_ERROR(
            "Req serialization failed in local service driver, serialization_type {}, pkg_path: {}, module_name: "
            "{}, func_name: {}",
            serializationType, clientInfo.pkg_path, clientInfo.module_name, clientInfo.func_name);
        return IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED;
    }

    // service req deserialization
    std::shared_ptr<void> serviceReqPtr = serviceInfo.req_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

    bool deserializeRet = serviceInfo.req_type_support_ref.Deserialize(
        serializationType, *(bufferArrayViewPtr->NativeHandle()), serviceReqPtr.get());

    if (!deserializeRet) [[unlikely]] {
        // Deserialization failed
        MW_ERROR(
            "Req deserialization failed in local service driver, serialization_type {}, pkg_path: {}, module_name: "
            "{}, func_name: {}",
            serializationType, serviceInfo.pkg_path, serviceInfo.module_name, serviceInfo.func_name);
        return IBMW_RPC_STATUS_SVR_DESERIALIZATION_FAILED;
    }

    // cache service req deserialization buf
    serviceInvokeWrapperPtr->req_serialization_cache.emplace(serializationType, bufferArrayViewPtr);

    // Create service rsp
    std::shared_ptr<void> serviceRspPtr = serviceInfo.rsp_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

    // Set callback.
    // Use weak_ptr for service_invoke_wrapper_ptr to avoid a circular
    // reference: the ServiceMessageFrame's .callback captures a shared_ptr to
    // itself.  If the server never invokes the callback, the cycle would
    // leak.  With weak_ptr, the message frame is freed when the server drops it.
    std::weak_ptr<ServiceMessageFrame> serviceInvokeWeak = serviceInvokeWrapperPtr;
    serviceInvokeWrapperPtr->callback = [cbCtxPtr{cb_ctx_ptr_}, serviceInvokeWeak, ctxPtr, curReqId, serviceReqPtr,
                                         serviceRspPtr,
                                         serializationType{std::move(serializationType)}](ibmw::rpc::Status status) {
        cbCtxPtr->OnSerializedResult(curReqId, serviceInvokeWeak, serializationType, status);
    };

    // Call service rpc
    serviceFuncWrapper.service_func(serviceInvokeWrapperPtr);
    return std::nullopt;
}

// Also used from the catch blocks of the noexcept Call(): a throwing client
// callback must not terminate the process.
void InProcessServiceDriver::FailCall(ServiceMessageFrame& clientCall, const std::optional<uint32_t>& recordedReqId,
                                      uint32_t code) noexcept
{
    try {
        if (!recordedReqId) {
            CallResultCallback(clientCall, ibmw::rpc::Status(code));
            return;
        }
        // cb_ctx_ptr_ lives as long as the driver.
        if (auto record = cb_ctx_ptr_->client_tool.GetRecord(*recordedReqId)) {
            CallResultCallback(**record, ibmw::rpc::Status(code));
        }
    } catch (...) {
        MW_ERROR("Client callback threw while reporting a failed call.");
    }
}

void InProcessServiceDriver::Call(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    // Once the call is recorded, every failure completion must claim the
    // record first, so that the result is delivered exactly once whichever of
    // the server answer, the timeout or the failure path gets there first
    // (COMM-015).
    std::optional<uint32_t> recordedReqId;

    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }
        // Check ctx
        std::string_view servicePkgPath;
        std::string_view serviceModuleName;
        if (auto error = ResolveServiceTarget(*clientCallWrapperPtr, servicePkgPath, serviceModuleName)) [[unlikely]] {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(*error));
            return;
        }

        const auto& clientInfo = clientCallWrapperPtr->info;
        const auto* serviceFuncWrapperPtr = FindServiceFunc(clientInfo.func_name, servicePkgPath, serviceModuleName);
        if (serviceFuncWrapperPtr == nullptr) [[unlikely]] {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        std::shared_ptr<ibmw::rpc::Context> ctxPtr;
        auto serviceInvokeWrapperPtr = CreateServerFrame(*serviceFuncWrapperPtr, *clientCallWrapperPtr, ctxPtr);

        // In the same pkg, or type support doesn't support serialization (e.g. ROS2 types),
        // call directly without serialization using copy-based delivery.
        const bool canSerialize = clientInfo.req_type_support_ref.SerializationTypesSupportedNum() > 0 &&
                                  clientInfo.rsp_type_support_ref.SerializationTypesSupportedNum() > 0;

        if (servicePkgPath == clientInfo.pkg_path || !canSerialize) {
            InvokeDirect(clientCallWrapperPtr, *serviceFuncWrapperPtr, serviceInvokeWrapperPtr, ctxPtr, recordedReqId);
            return;
        }

        // Not within a pkg, it needs to be serialized and enable timeout function
        if (auto error = InvokeSerialized(clientCallWrapperPtr, *serviceFuncWrapperPtr, serviceInvokeWrapperPtr, ctxPtr,
                                          recordedReqId)) [[unlikely]] {
            FailCall(*clientCallWrapperPtr, recordedReqId, *error);
        }
    } catch (const std::exception& e) {
        // Includes exceptions thrown by service_func itself, which may still own
        // the answer callback: FailCall() only completes if it wins the record.
        MW_ERROR("Local service call failed: {}", e.what());
        FailCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR);
    } catch (...) {
        MW_ERROR("Local service call failed with a non-std exception.");
        FailCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR);
    }
}

void InProcessServiceDriver::CallbackContext::OnDirectResult(uint32_t reqId, ibmw::rpc::Status status)
{
    auto msgRecorder = client_tool.GetRecord(reqId);
    if (!msgRecorder) [[unlikely]] {
        MW_TRACE("Can not get req id {} from recorder (timeout or duplicate).", reqId);
        return;
    }
    auto clientCallWrapperPtr = std::move(*msgRecorder);
    CallResultCallback(*clientCallWrapperPtr, status);
}

void InProcessServiceDriver::CallbackContext::OnSerializedResult(
    uint32_t curReqId, const std::weak_ptr<ServiceMessageFrame>& serviceInvokeWeak,
    const std::string& serializationType, ibmw::rpc::Status status)
{
    auto msgRecorder = client_tool.GetRecord(curReqId);
    if (!msgRecorder) [[unlikely]] {
        // No record is found, which means that the call has timed out. The record has been deleted after the timeout
        // process is gone.
        MW_TRACE("Can not get req id {} from recorder.", curReqId);
        return;
    }

    auto serviceInvokeWrapperPtr = serviceInvokeWeak.lock();
    if (!serviceInvokeWrapperPtr) [[unlikely]] {
        MW_ERROR("Service message frame expired before callback for req id {}.", curReqId);
        auto clientCallWrapperPtr = std::move(*msgRecorder);
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_SVR_DRIVER_INTERNAL_ERROR));
        return;
    }

    // Get the record
    auto clientCallWrapperPtr = std::move(*msgRecorder);
    const auto& clientInfo = clientCallWrapperPtr->info;

    const auto& serviceInfo = serviceInvokeWrapperPtr->info;

    // service rsp serialization
    auto bufferArrayViewPtr = TrySerializeRspWithCache(*serviceInvokeWrapperPtr, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        // Serialization failed
        MW_ERROR(
            "Rsp serialization failed in local service driver, serialization_type {}, pkg_path: {}, module_name: {}, "
            "func_name: {}",
            serializationType, serviceInfo.pkg_path, serviceInfo.module_name, serviceInfo.func_name);

        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED));

        return;
    }

    // client rsp deserialization
    bool deserializeRet = clientInfo.rsp_type_support_ref.Deserialize(
        serializationType, *(bufferArrayViewPtr->NativeHandle()), clientCallWrapperPtr->rsp_ptr);

    if (!deserializeRet) {
        // Deserialization failed
        MW_ERROR(
            "Rsp deserialization failed in local service driver, serialization_type {}, pkg_path: {}, module_name: {}, "
            "func_name: {}",
            serializationType, clientInfo.pkg_path, clientInfo.module_name, clientInfo.func_name);

        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));

        return;
    }

    // cache client rsp deserialization buf
    clientCallWrapperPtr->rsp_serialization_cache.emplace(serializationType, bufferArrayViewPtr);

    // Calling callback
    CallResultCallback(*clientCallWrapperPtr, status);
}

void InProcessServiceDriver::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = getExecutorFunc;
}

} // namespace ibmw::runtime::core::service
