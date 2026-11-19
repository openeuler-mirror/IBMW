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

#pragma once

#include <atomic>

#include "c/util/function_base.h"
#include "cpp/service/rpc_handle.h"
#include "engine/service/service_driver.h"
#include "engine/service/service_framework_async_filter.h"
#include "base/log_util.h"

namespace ibmw::runtime::core::service {

// Reports the client result exactly once. If every reference is dropped before
// a driver reports a result, the destructor reports an internal error instead
// of leaving the caller waiting forever.
class ClientCompletion {
public:
    explicit ClientCompletion(ibmw::rpc::ClientCallback&& callback) noexcept : callback_(std::move(callback)) {}
    ClientCompletion(const ClientCompletion&) = delete;
    ClientCompletion& operator=(const ClientCompletion&) = delete;

    ~ClientCompletion()
    {
        if (done_) {
            return;
        }
        try {
            callback_(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
        } catch (...) {
            // A destructor path must not throw; the callback has been given its chance.
        }
    }

    void Complete(uint32_t code)
    {
        if (done_) {
            return;
        }
        done_ = true;
        callback_(code);
    }

private:
    ibmw::rpc::ClientCallback callback_;
    bool done_ = false;
};

struct RegisterServiceFuncAccessInfoWrapper {
    std::string_view pkg_path;
    std::string_view module_name;

    ibmw_string_view_t func_name;
    const void* custom_type_support_ptr;
    const ibmw_type_support_base_t* req_type_support;
    const ibmw_type_support_base_t* rsp_type_support;
    ibmw_function_base_t* service_func;
};

struct RegisterClientFuncAccessInfoWrapper {
    std::string_view pkg_path;
    std::string_view module_name;

    ibmw_string_view_t func_name;
    const void* custom_type_support_ptr;
    const ibmw_type_support_base_t* req_type_support;
    const ibmw_type_support_base_t* rsp_type_support;
};

struct CallAccessInfoWrapper {
    std::string_view pkg_path;
    std::string_view module_name;

    ibmw_string_view_t func_name;
    const ibmw_service_context_base_t* ctx_ptr;
    const void* req_ptr;
    void* rsp_ptr;
    ibmw_function_base_t* callback;
};

class ServiceDriverDispatcher {
public:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    ServiceDriverDispatcher() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~ServiceDriverDispatcher() = default;

    ServiceDriverDispatcher(const ServiceDriverDispatcher&) = delete;
    ServiceDriverDispatcher& operator=(const ServiceDriverDispatcher&) = delete;

    void Initialize();
    void Start();
    void Shutdown();

    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    void SetServiceCatalog(ServiceCatalog* serviceCatalogPtr);

    void SetClientsFiltersRules(const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);
    void SetServersFiltersRules(const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);

    void SetClientFrameworkAsyncRpcFilterBus(FrameworkAsyncRpcFilterBus* ptr);
    void SetServerFrameworkAsyncRpcFilterBus(FrameworkAsyncRpcFilterBus* ptr);

    void SetClientsDriversRules(const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);
    void SetServersDriversRules(const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);

    void RegisterRpcDriver(ServiceDriver* rpcDriverPtr);

    bool RegisterServiceFunc(RegisterServiceFuncAccessInfoWrapper&& wrapper);
    bool RegisterClientFunc(RegisterClientFuncAccessInfoWrapper&& wrapper);
    void Call(CallAccessInfoWrapper&& wrapper);

    using FuncDriverInfoMap = std::unordered_map<std::string_view, std::vector<std::string_view>>;
    FuncDriverInfoMap GetClientsDriverInfo() const;
    FuncDriverInfoMap GetServersDriverInfo() const;

private:
    void CallImpl(CallAccessInfoWrapper& wrapper, std::shared_ptr<ClientCompletion>& completionPtr,
                  std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr);
    void FailCall(const std::shared_ptr<ClientCompletion>& completionPtr,
                  const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr) noexcept;

    bool RegisterServiceFuncToDrivers(std::string_view funcName, const ServiceFuncWrapper& serviceFuncWrapperRef);
    // Runs after the client filters: picks the driver and hands the call to it.
    void DispatchCall(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr);
    void DispatchToAddr(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr, std::string_view toAddr,
                        const std::vector<ServiceDriver*>& driverPtrVec);
    std::vector<ServiceDriver*> FindDriversByName(const std::vector<std::string>& enableDrivers);
    std::vector<ServiceDriver*> GetDriversByRules(
        std::string_view funcName, const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);

    std::vector<std::string> GetFilterRules(std::string_view funcName,
                                            const std::vector<std::pair<std::string, std::vector<std::string>>>& rules);

private:
    std::atomic<State> state_ = State::kPreInit;
    uint64_t client_index_ = 0;
    uint64_t server_index_ = 0;

    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    ServiceCatalog* service_catalog_ptr_ = nullptr;

    // filter
    std::vector<std::pair<std::string, std::vector<std::string>>> clients_filters_rules_;
    std::vector<std::pair<std::string, std::vector<std::string>>> servers_filters_rules_;

    FrameworkAsyncRpcFilterBus* client_filter_bus_ptr_ = nullptr;
    FrameworkAsyncRpcFilterBus* server_filter_bus_ptr_ = nullptr;

    // driver
    std::vector<ServiceDriver*> rpc_driver_index_vec_;
    std::unordered_map<std::string_view, ServiceDriver*> rpc_driver_index_map_;

    std::vector<std::pair<std::string, std::vector<std::string>>> clients_drivers_rules_;
    std::vector<std::pair<std::string, std::vector<std::string>>> servers_drivers_rules_;

    std::unordered_map<std::string, std::vector<ServiceDriver*>, ibmw::common::util::StringHash, std::equal_to<>>
        clients_driver_index_map_;

    std::unordered_map<std::string, std::vector<ServiceDriver*>, ibmw::common::util::StringHash, std::equal_to<>>
        servers_driver_index_map_;

    std::unordered_map<std::string, std::atomic<uint32_t>, ibmw::common::util::StringHash, std::equal_to<>>
        request_id_map_;
};
} // namespace ibmw::runtime::core::service
