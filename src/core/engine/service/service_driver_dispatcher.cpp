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

#include "engine/service/service_driver_dispatcher.h"
#include <regex>
#include <vector>
#include "c/service/rpc_context_base.h"

#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "engine/service/service_driver_tools.h"

namespace ibmw::runtime::core::service {

namespace {
constexpr std::chrono::seconds DEFAULT_RPC_TIMEOUT{5};

// Hands one server frame to the user service function; the frame callback answers the caller.
void InvokeServiceFunc(ibmw::rpc::ServiceFunc& serviceFunc,
                       const std::shared_ptr<ServiceMessageFrame>& invokeWrapperPtr)
{
    auto callback = std::move(invokeWrapperPtr->callback);
    invokeWrapperPtr->callback = nullptr;
    auto serviceCallback = std::make_shared<ibmw::rpc::ServiceCallback>(
        [callback{std::move(callback)}](uint32_t status) { callback(ibmw::rpc::Status(status)); });

    // set request id into context if available
    auto& ctxRef = invokeWrapperPtr->ctx_ref;
    ctxRef.SetMetaValue(IBMW_RPC_CONTEXT_KEY_RESPONSE_ID, ctxRef.GetMetaValue(IBMW_RPC_CONTEXT_KEY_REQUEST_ID));

    serviceFunc(invokeWrapperPtr->ctx_ref.NativeHandle(), invokeWrapperPtr->req_ptr, invokeWrapperPtr->rsp_ptr,
                serviceCallback->NativeHandle());
}

} // namespace

void ServiceDriverDispatcher::Initialize()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Service driver bus can only be initialized once.");
}

void ServiceDriverDispatcher::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (auto& driver : rpc_driver_index_vec_) {
        MW_TRACE("Start service driver '{}'.", driver->Name());
        driver->Start();
    }
}

void ServiceDriverDispatcher::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    size_t errorCount = 0;
    std::string firstError;
    for (auto& driver : rpc_driver_index_vec_) {
        MW_TRACE("Shutdown service driver '{}'.", driver->Name());
        try {
            driver->Shutdown();
        } catch (const std::exception& e) {
            ++errorCount;
            if (firstError.empty()) {
                firstError = e.what();
            }
            MW_ERROR("Shutdown service driver '{}' failed: {}", driver->Name(), e.what());
        } catch (...) {
            ++errorCount;
            if (firstError.empty()) {
                firstError = "unknown exception";
            }
            MW_ERROR("Shutdown service driver '{}' failed: unknown exception", driver->Name());
        }
    }
    if (errorCount != 0) {
        MW_ERROR("Service driver shutdown completed with {} error(s); first error: {}", errorCount, firstError);
    }
}

void ServiceDriverDispatcher::SetServiceCatalog(ServiceCatalog* serviceCatalogPtr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    service_catalog_ptr_ = serviceCatalogPtr;
}

void ServiceDriverDispatcher::SetClientFrameworkAsyncRpcFilterBus(FrameworkAsyncRpcFilterBus* ptr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    client_filter_bus_ptr_ = ptr;
}

void ServiceDriverDispatcher::SetServerFrameworkAsyncRpcFilterBus(FrameworkAsyncRpcFilterBus* ptr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    server_filter_bus_ptr_ = ptr;
}

void ServiceDriverDispatcher::SetClientsFiltersRules(
    const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    clients_filters_rules_ = rules;
}

void ServiceDriverDispatcher::SetServersFiltersRules(
    const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    servers_filters_rules_ = rules;
}

void ServiceDriverDispatcher::SetClientsDriversRules(
    const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    clients_drivers_rules_ = rules;
}

void ServiceDriverDispatcher::SetServersDriversRules(
    const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    servers_drivers_rules_ = rules;
}

void ServiceDriverDispatcher::RegisterRpcDriver(ServiceDriver* rpcDriverPtr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    rpc_driver_index_vec_.emplace_back(rpcDriverPtr);
    rpc_driver_index_map_.emplace(rpcDriverPtr->Name(), rpcDriverPtr);
}

bool ServiceDriverDispatcher::RegisterServiceFunc(RegisterServiceFuncAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Service func can only be registered when state is 'Init'.");
        return false;
    }

    if (wrapper.req_type_support == nullptr || wrapper.rsp_type_support == nullptr) [[unlikely]] {
        MW_ERROR("Msg type support is null.");
        return false;
    }

    if (wrapper.service_func == nullptr) [[unlikely]] {
        MW_ERROR("Service func is null.");
        return false;
    }

    auto funcName = ibmw::util::ToStdStringView(wrapper.func_name);

    // Create func wrapper
    auto serviceFuncWrapperPtr = std::make_unique<ServiceFuncWrapper>();
    serviceFuncWrapperPtr->info =
        ServiceInfo{.func_name = std::string(funcName),
                    .pkg_path = std::string(wrapper.pkg_path),
                    .module_name = std::string(wrapper.module_name),
                    .index = ++server_index_,
                    .custom_type_support_ptr = wrapper.custom_type_support_ptr,
                    .req_type_support_ref = ibmw::util::TypeSupportRef(wrapper.req_type_support),
                    .rsp_type_support_ref = ibmw::util::TypeSupportRef(wrapper.rsp_type_support)};

    // Create filter
    auto filterNameVec = GetFilterRules(funcName, servers_filters_rules_);
    server_filter_bus_ptr_->CreateFilterCollectorIfNotExist(funcName, filterNameVec);

    // Register func wrapper
    const auto& filterCollector = server_filter_bus_ptr_->GetFilterCollector(funcName);

    auto serviceFuncSharedPtr = std::make_shared<ibmw::rpc::ServiceFunc>(wrapper.service_func);

    serviceFuncWrapperPtr->service_func =
        [&filterCollector, serviceFuncSharedPtr](const std::shared_ptr<ServiceMessageFrame>& invokeWrapperPtr) {
            filterCollector.InvokeRpc(
                [serviceFuncPtr =
                     serviceFuncSharedPtr.get()](const std::shared_ptr<ServiceMessageFrame>& invokeWrapperPtr) {
                    InvokeServiceFunc(*serviceFuncPtr, invokeWrapperPtr);
                },
                invokeWrapperPtr);
        };

    const auto& serviceFuncWrapperRef = *serviceFuncWrapperPtr;

    if (!service_catalog_ptr_->RegisterServiceFunc(std::move(serviceFuncWrapperPtr))) {
        return false;
    }

    return RegisterServiceFuncToDrivers(funcName, serviceFuncWrapperRef);
}

bool ServiceDriverDispatcher::RegisterServiceFuncToDrivers(std::string_view funcName,
                                                           const ServiceFuncWrapper& serviceFuncWrapperRef)
{
    auto driverItr = servers_driver_index_map_.find(funcName);
    if (driverItr == servers_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(funcName, servers_drivers_rules_);
        auto emplaceRet = servers_driver_index_map_.emplace(funcName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    bool ret = true;
    for (auto& itr : driverItr->second) {
        MW_TRACE("Register service func '{}' to driver '{}'.", funcName, itr->Name());
        ret &= itr->RegisterServiceFunc(serviceFuncWrapperRef);
    }
    return ret;
}

bool ServiceDriverDispatcher::RegisterClientFunc(RegisterClientFuncAccessInfoWrapper&& wrapper)
{
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("Client func can only be registered when state is 'Init'.");
        return false;
    }

    if (wrapper.req_type_support == nullptr || wrapper.rsp_type_support == nullptr) [[unlikely]] {
        MW_ERROR("Msg type support is null.");
        return false;
    }

    auto funcName = ibmw::util::ToStdStringView(wrapper.func_name);

    // Create func wrapper
    auto clientFuncWrapperPtr = std::make_unique<ClientFuncWrapper>();
    clientFuncWrapperPtr->info =
        ServiceInfo{.func_name = std::string(funcName),
                    .pkg_path = std::string(wrapper.pkg_path),
                    .module_name = std::string(wrapper.module_name),
                    .index = ++client_index_,
                    .custom_type_support_ptr = wrapper.custom_type_support_ptr,
                    .req_type_support_ref = ibmw::util::TypeSupportRef(wrapper.req_type_support),
                    .rsp_type_support_ref = ibmw::util::TypeSupportRef(wrapper.rsp_type_support)};

    // initialize request_id for this func  (only in Init state)
    request_id_map_.try_emplace(std::string(funcName), 0);

    // Create filter
    auto filterNameVec = GetFilterRules(funcName, clients_filters_rules_);
    client_filter_bus_ptr_->CreateFilterCollectorIfNotExist(funcName, filterNameVec);

    // Register func wrapper
    const auto& clientFuncWrapperRef = *clientFuncWrapperPtr;

    if (!service_catalog_ptr_->RegisterClientFunc(std::move(clientFuncWrapperPtr))) {
        return false;
    }

    auto driverItr = clients_driver_index_map_.find(funcName);
    if (driverItr == clients_driver_index_map_.end()) {
        auto driverPtrVec = GetDriversByRules(funcName, clients_drivers_rules_);
        auto emplaceRet = clients_driver_index_map_.emplace(funcName, std::move(driverPtrVec));
        driverItr = emplaceRet.first;
    }

    bool ret = true;
    for (auto& itr : driverItr->second) {
        MW_TRACE("Register client func '{}' to driver '{}'.", funcName, itr->Name());
        ret &= itr->RegisterClientFunc(clientFuncWrapperRef);
    }
    return ret;
}

// Reached from noexcept C ABI entry points: every failure is reported through
// the client callback (exactly once) instead of an exception.
void ServiceDriverDispatcher::Call(CallAccessInfoWrapper&& wrapper)
{
    auto completionPtr = std::make_shared<ClientCompletion>(ibmw::rpc::ClientCallback(wrapper.callback));

    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("Service call '{}' rejected: service dispatcher is not started.",
                util::ToStdStringView(wrapper.func_name));
        completionPtr->Complete(IBMW_RPC_STATUS_CLI_NOT_READY);
        return;
    }

    std::shared_ptr<ServiceMessageFrame> clientCallWrapperPtr;
    try {
        CallImpl(wrapper, completionPtr, clientCallWrapperPtr);
    } catch (const std::exception& e) {
        MW_ERROR("Service call '{}' failed: {}", util::ToStdStringView(wrapper.func_name), e.what());
        FailCall(completionPtr, clientCallWrapperPtr);
    } catch (...) {
        MW_ERROR("Service call '{}' failed with a non-std exception.", util::ToStdStringView(wrapper.func_name));
        FailCall(completionPtr, clientCallWrapperPtr);
    }
}

// Before the frame owns the callback, call it directly; afterwards go through
// CallResultCallback(), which is a no-op if a result was already delivered.
void ServiceDriverDispatcher::FailCall(const std::shared_ptr<ClientCompletion>& completionPtr,
                                       const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    if (clientCallWrapperPtr && clientCallWrapperPtr->callback) {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
    } else if (completionPtr) {
        try {
            completionPtr->Complete(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
        } catch (...) {
            // The completion is reported best effort; the caller has nothing to roll back.
        }
    }
}

void ServiceDriverDispatcher::DispatchToAddr(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                                             std::string_view toAddr, const std::vector<ServiceDriver*>& driverPtrVec)
{
    std::string_view funcName = clientCallWrapperPtr->info.func_name;
    // to_addr format: driver_name://url_str
    MW_TRACE("Service call use the specified address '{}', func name '{}'.", toAddr, funcName);
    auto pos = toAddr.find("://");
    if (pos != std::string_view::npos) {
        auto addrDriver = toAddr.substr(0, pos);

        auto driverItr = rpc_driver_index_map_.find(addrDriver);
        if (driverItr != rpc_driver_index_map_.end()) {
            auto* driverPtr = driverItr->second;

            if (std::find(driverPtrVec.begin(), driverPtrVec.end(), driverPtr) != driverPtrVec.end()) {
                driverPtr->Call(clientCallWrapperPtr);
                return;
            }
        }
    }
    MW_ERROR("Service call address '{}' is invalid, func name '{}'.", toAddr, funcName);
    CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_ADDR));
}

void ServiceDriverDispatcher::DispatchCall(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr)
{
    // When timeout is not set, the default 5s timeout
    if (clientCallWrapperPtr->ctx_ref.Timeout().count() == 0) {
        clientCallWrapperPtr->ctx_ref.SetTimeout(DEFAULT_RPC_TIMEOUT);
    }

    std::string_view funcName = clientCallWrapperPtr->info.func_name;

    auto findItr = clients_driver_index_map_.find(funcName);

    if (findItr == clients_driver_index_map_.end()) [[unlikely]] {
        MW_WARN("Service call found no driver to handle, func name '{}'.", funcName);
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_NO_DRIVER_TO_HANDLE));
        return;
    }

    const auto& driverPtrVec = findItr->second;

    if (driverPtrVec.empty()) [[unlikely]] {
        MW_WARN("Service call found no driver to handle, func name '{}'.", funcName);
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_NO_DRIVER_TO_HANDLE));
        return;
    }

    // If a driver is specified in ctx, the specified driver is used
    std::string_view toAddr(clientCallWrapperPtr->ctx_ref.GetToAddr());
    if (!toAddr.empty()) {
        DispatchToAddr(clientCallWrapperPtr, toAddr, driverPtrVec);
        return;
    }

    // Use the first driver of the configuration
    auto& driver = *(driverPtrVec[0]);
    MW_TRACE("Service call use driver '{}', func name '{}'.", driver.Name(), funcName);
    clientCallWrapperPtr->ctx_ref.SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, driver.Name());
    driver.Call(clientCallWrapperPtr);
}

void ServiceDriverDispatcher::CallImpl(CallAccessInfoWrapper& wrapper, std::shared_ptr<ClientCompletion>& completionPtr,
                                       std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr)
{
    auto funcName = util::ToStdStringView(wrapper.func_name);
    ibmw::rpc::ContextRef ctxRef(wrapper.ctx_ptr);

    // Find registered func
    const auto* clientFuncWrapperPtr =
        service_catalog_ptr_->GetClientFuncWrapperPtr(funcName, wrapper.pkg_path, wrapper.module_name);

    // If func is not registered
    if (clientFuncWrapperPtr == nullptr) [[unlikely]] {
        MW_WARN("Func is not registered, func: {}, pkg: {}, module: {}", funcName, wrapper.pkg_path,
                wrapper.module_name);

        completionPtr->Complete(IBMW_RPC_STATUS_CLI_FUNC_NOT_REGISTERED);
        return;
    }

    // Check ctx; claimed atomically so concurrent calls cannot both pass.
    if (ctxRef.GetType() != ibmw_rpc_context_type_t::IBMW_RPC_CLIENT_CONTEXT || !ctxRef.TrySetUsed()) {
        completionPtr->Complete(IBMW_RPC_STATUS_CLI_INVALID_CONTEXT);
        return;
    }

    // set request id into context if available
    auto it = request_id_map_.find(funcName);
    if (it != request_id_map_.end()) {
        uint32_t seq = ++(it->second);
        ctxRef.SetMetaValue(IBMW_RPC_CONTEXT_KEY_REQUEST_ID, std::to_string(seq));
    }

    if (ctxRef.GetSerializationType().empty()) {
        const auto& reqTs = clientFuncWrapperPtr->info.req_type_support_ref;
        if (reqTs.SerializationTypesSupportedNum() > 0) {
            ctxRef.SetSerializationType(reqTs.DefaultSerializationType());
        }
        // If no serialization types supported (e.g. ROS2 types), leave empty.
        // The local driver will use copy-based delivery instead of serialization.
    }

    // Find filter
    const auto& filterCollector = client_filter_bus_ptr_->GetFilterCollector(funcName);

    // Create a wrapper
    clientCallWrapperPtr = std::make_shared<ServiceMessageFrame>(ServiceMessageFrame{
        .info = clientFuncWrapperPtr->info, .req_ptr = wrapper.req_ptr, .rsp_ptr = wrapper.rsp_ptr, .ctx_ref = ctxRef});

    // No reference back to the frame: if a driver drops the frame without a
    // result, the frame and the completion are freed and the caller is told.
    clientCallWrapperPtr->callback = [completionPtr{std::move(completionPtr)}](ibmw::rpc::Status status) {
        completionPtr->Complete(status.Code());
    };

    // Initiate a call
    filterCollector.InvokeRpc(
        [this](const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr) {
            DispatchCall(clientCallWrapperPtr);
        },
        clientCallWrapperPtr);
}

ServiceDriverDispatcher::FuncDriverInfoMap ServiceDriverDispatcher::GetClientsDriverInfo() const
{
    std::unordered_map<std::string_view, std::vector<std::string_view>> result;
    for (const auto& itr : clients_driver_index_map_) {
        std::vector<std::string_view> driversName;
        driversName.reserve(itr.second.size());
        for (const auto& item : itr.second) {
            driversName.emplace_back(item->Name());
        }

        result.emplace(itr.first, std::move(driversName));
    }

    return result;
}

ServiceDriverDispatcher::FuncDriverInfoMap ServiceDriverDispatcher::GetServersDriverInfo() const
{
    std::unordered_map<std::string_view, std::vector<std::string_view>> result;
    for (const auto& itr : servers_driver_index_map_) {
        std::vector<std::string_view> driversName;
        for (const auto& item : itr.second) {
            driversName.emplace_back(item->Name());
        }

        result.emplace(itr.first, std::move(driversName));
    }

    return result;
}

std::vector<ServiceDriver*> ServiceDriverDispatcher::FindDriversByName(const std::vector<std::string>& enableDrivers)
{
    std::vector<ServiceDriver*> driverPtrVec;

    for (const auto& driverName : enableDrivers) {
        auto itr = std::find_if(
            rpc_driver_index_vec_.begin(), rpc_driver_index_vec_.end(),
            [&driverName](const ServiceDriver* driverPtr) -> bool { return driverPtr->Name() == driverName; });

        if (itr == rpc_driver_index_vec_.end()) [[unlikely]] {
            MW_WARN("Can not find '{}' in driver list.", driverName);
            continue;
        }

        driverPtrVec.emplace_back(*itr);
    }

    return driverPtrVec;
}

std::vector<ServiceDriver*> ServiceDriverDispatcher::GetDriversByRules(
    std::string_view funcName, const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    for (const auto& item : rules) {
        const auto& funcRegex = item.first;
        const auto& enableDrivers = item.second;

        try {
            if (std::regex_match(funcName.begin(), funcName.end(), std::regex(funcRegex, std::regex::ECMAScript))) {
                return FindDriversByName(enableDrivers);
            }
        } catch (const std::exception& e) {
            MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", funcRegex, funcName, e.what());
        }
    }

    return {};
}

std::vector<std::string> ServiceDriverDispatcher::GetFilterRules(
    std::string_view funcName, const std::vector<std::pair<std::string, std::vector<std::string>>>& rules)
{
    for (const auto& item : rules) {
        const auto& funcRegex = item.first;
        const auto& filters = item.second;

        try {
            if (std::regex_match(funcName.begin(), funcName.end(), std::regex(funcRegex, std::regex::ECMAScript))) {
                return filters;
            }
        } catch (const std::exception& e) {
            MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", funcRegex, funcName, e.what());
        }
    }

    return {};
}

} // namespace ibmw::runtime::core::service
