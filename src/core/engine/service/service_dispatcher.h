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

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "cpp/executor/executor.h"
#include "engine/isubsystem.h"
#include "engine/service/service_driver_dispatcher.h"
#include "engine/service/service_access.h"
#include "engine/core_types.h"

namespace ibmw::runtime::core::service {

class ServiceDispatcher : public ISubsystem {
public:
    struct Options {
        struct DriverOptions {
            std::string type;
            YAML::Node options;
        };
        std::vector<DriverOptions> drivers_options;

        struct ClientOptions {
            std::string func_name;
            std::vector<std::string> enable_drivers;
            std::vector<std::string> enable_filters;
        };
        std::vector<ClientOptions> clients_options;

        struct ServerOptions {
            std::string func_name;
            std::vector<std::string> enable_drivers;
            std::vector<std::string> enable_filters;
        };
        std::vector<ServerOptions> servers_options;
    };

public:
    ServiceDispatcher() = default;
    ~ServiceDispatcher() override = default;

    ServiceDispatcher(const ServiceDispatcher&) = delete;
    ServiceDispatcher& operator=(const ServiceDispatcher&) = delete;

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    const Options& GetOptions() const { return options_; }

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const override;

    void RegisterRpcDriver(std::unique_ptr<ServiceDriver>&& rpcDriverPtr);

    void RegisterGetExecutorFunc(
        const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

    const ServiceAccess& GetRpcAccess(const util::ModuleDetailInfo& moduleInfo);
    const ServiceAccess& GetRpcAccess(std::string_view moduleName = "core")
    {
        return GetRpcAccess(util::ModuleDetailInfo{.module_name = std::string(moduleName), .pkg_path = "core"});
    }

    void RegisterClientFilter(std::string_view name, FrameworkAsyncRpcFilter&& filter);
    void RegisterServerFilter(std::string_view name, FrameworkAsyncRpcFilter&& filter);

    void AddPassedContextMetaKeys(const std::unordered_set<std::string>& keys);

    const ServiceCatalog* GetServiceCatalog() const;
    const std::vector<ServiceDriver*>& GetUsedRpcDriver() const;
    const ServiceDriverDispatcher& GetServiceDriverDispatcher() const;
    const FrameworkAsyncRpcFilterBus& GetClientFilterBus() const;
    const FrameworkAsyncRpcFilterBus& GetServerFilterBus() const;

private:
    void RegisterInProcessServiceDriver();
    void RegisterDebugLogFilter();
    void DebugLogClientCall(const std::shared_ptr<ServiceMessageFrame>& ptr, FrameworkAsyncRpcHandle&& h);
    void DebugLogServerCall(const std::shared_ptr<ServiceMessageFrame>& ptr, FrameworkAsyncRpcHandle&& h);
    void LogClientCallResult(ServiceMessageFrame& frame, ibmw::rpc::Status status);
    void LogServerCallResult(ServiceMessageFrame& frame, ibmw::rpc::Status status);
    std::vector<std::string> InitializeRpcDrivers();
    void SetDispatchRules(const std::vector<std::string>& rpcDriverNameVec);
    // One row per func: the modules registering it, its drivers and its filters.
    template <class IndexMap, class DriverInfo>
    std::vector<std::vector<std::string>> BuildFuncInfoTable(const IndexMap& indexMap, const DriverInfo& driverInfo,
                                                             const FrameworkAsyncRpcFilterBus& filterBus) const;

private:
    Options options_;

    std::function<ibmw::executor::ExecutorHandle(std::string_view)> get_executor_func_;

    std::unordered_set<std::string> passed_context_meta_keys_;

    FrameworkAsyncRpcFilterBus client_filter_bus_;
    FrameworkAsyncRpcFilterBus server_filter_bus_;

    std::unique_ptr<ServiceCatalog> service_catalog_ptr_;

    std::vector<std::unique_ptr<ServiceDriver>> rpc_driver_vec_;
    std::vector<ServiceDriver*> used_rpc_driver_vec_;

    ServiceDriverDispatcher service_driver_dispatcher_;

    std::unordered_map<std::string, std::unique_ptr<ServiceAccess>> service_access_map_;
};

} // namespace ibmw::runtime::core::service
