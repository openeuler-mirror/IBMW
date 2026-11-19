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

#include "engine/service/service_dispatcher.h"
#include "engine/service/service_dispatcher_yaml.h"
#include "engine/service/inprocess_service.h"

namespace ibmw::runtime::core::service {

void ServiceDispatcher::Initialize(YAML::Node optionsNode)
{
    RegisterInProcessServiceDriver();
    RegisterDebugLogFilter();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Service dispatcher can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    service_catalog_ptr_ = std::make_unique<ServiceCatalog>();
    service_catalog_ptr_->SetLogger(logger_ptr_);

    service_driver_dispatcher_.SetLogger(logger_ptr_);
    service_driver_dispatcher_.SetServiceCatalog(service_catalog_ptr_.get());
    service_driver_dispatcher_.SetClientFrameworkAsyncRpcFilterBus(&client_filter_bus_);
    service_driver_dispatcher_.SetServerFrameworkAsyncRpcFilterBus(&server_filter_bus_);

    std::vector<std::string> rpcDriverNameVec;

    // Initialize the specified driver according to the configuration
    for (auto& driverOptions : options_.drivers_options) {
        auto finditr = std::find_if(rpc_driver_vec_.begin(), rpc_driver_vec_.end(),
                                    [&driverOptions](const auto& ptr) { return ptr->Name() == driverOptions.type; });

        MW_REQUIRE(finditr != rpc_driver_vec_.end(), "Invalid service driver type '{}'", driverOptions.type);

        (*finditr)->SetServiceCatalog(service_catalog_ptr_.get());
        (*finditr)->Initialize(driverOptions.options);

        service_driver_dispatcher_.RegisterRpcDriver(finditr->get());

        used_rpc_driver_vec_.emplace_back(finditr->get());
        rpcDriverNameVec.emplace_back((*finditr)->Name());
    }

    // Set rules
    std::vector<std::pair<std::string, std::vector<std::string>>> clientDriversRules;
    std::vector<std::pair<std::string, std::vector<std::string>>> clientFiltersRules;
    for (const auto& item : options_.clients_options) {
        for (const auto& driverName : item.enable_drivers) {
            MW_REQUIRE(
                std::find(rpcDriverNameVec.begin(), rpcDriverNameVec.end(), driverName) != rpcDriverNameVec.end(),
                "Invalid service driver type '{}' for func '{}'", driverName, item.func_name);
        }

        clientDriversRules.emplace_back(item.func_name, item.enable_drivers);
        clientFiltersRules.emplace_back(item.func_name, item.enable_filters);
    }
    service_driver_dispatcher_.SetClientsDriversRules(clientDriversRules);
    service_driver_dispatcher_.SetClientsFiltersRules(clientFiltersRules);

    std::vector<std::pair<std::string, std::vector<std::string>>> serverDriversRules;
    std::vector<std::pair<std::string, std::vector<std::string>>> serverFiltersRules;
    for (const auto& item : options_.servers_options) {
        for (const auto& driverName : item.enable_drivers) {
            MW_REQUIRE(
                std::find(rpcDriverNameVec.begin(), rpcDriverNameVec.end(), driverName) != rpcDriverNameVec.end(),
                "Invalid service driver type '{}' for func '{}'", driverName, item.func_name);
        }

        serverDriversRules.emplace_back(item.func_name, item.enable_drivers);
        serverFiltersRules.emplace_back(item.func_name, item.enable_filters);
    }
    service_driver_dispatcher_.SetServersDriversRules(serverDriversRules);
    service_driver_dispatcher_.SetServersFiltersRules(serverFiltersRules);

    // Initialize driver bus
    service_driver_dispatcher_.Initialize();

    optionsNode = options_;

    MW_INFO("[RPC] initialized");
}

void ServiceDispatcher::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    service_driver_dispatcher_.Start();

    MW_INFO("[RPC] started");
}

void ServiceDispatcher::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    MW_INFO("[RPC] stopped");

    // Stop and destroy the drivers first: their threads may still be inside
    // callbacks that use the access objects, the catalog or the filters.
    service_driver_dispatcher_.Shutdown();

    rpc_driver_vec_.clear();

    service_access_map_.clear();

    service_catalog_ptr_.reset();

    server_filter_bus_.Clear();
    client_filter_bus_.Clear();

    get_executor_func_ = nullptr;
}

std::list<std::pair<std::string, std::string>> ServiceDispatcher::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::vector<std::vector<std::string>> clientInfoTable = {{"func", "module", "drivers", "filters"}};

    const auto& clientDriverInfo = service_driver_dispatcher_.GetClientsDriverInfo();
    const auto& clientIndexMap = service_catalog_ptr_->GetClientIndexMap();

    // Used to track entries with the same func_name
    std::unordered_map<std::string_view, size_t> clientFuncIndices;

    for (const auto& clientIndexItr : clientIndexMap) {
        auto funcName = clientIndexItr.first;
        auto clientDriverItr = clientDriverInfo.find(funcName);
        MW_REQUIRE(clientDriverItr != clientDriverInfo.end(), "Invalid rpc catalog info.");

        auto filterNameVec = client_filter_bus_.GetFilterNameVec(funcName);

        for (const auto& item : clientIndexItr.second) {
            auto it = clientFuncIndices.find(funcName);

            if (it != clientFuncIndices.end()) {
                clientInfoTable[it->second][1] += "\n" + item->info.module_name;
            } else {
                clientInfoTable.push_back({std::string(funcName), item->info.module_name,
                                           ibmw::common::util::JoinVec(clientDriverItr->second, ","),
                                           ibmw::common::util::JoinVec(filterNameVec, ",")});
                clientFuncIndices.emplace(funcName, clientInfoTable.size() - 1);
            }
        }
    }

    std::vector<std::vector<std::string>> serverInfoTable = {{"func", "module", "drivers", "filters"}};

    const auto& serverDriverInfo = service_driver_dispatcher_.GetServersDriverInfo();
    const auto& serverIndexMap = service_catalog_ptr_->GetServiceIndexMap();

    // Used to track entries with the same func_name
    std::unordered_map<std::string_view, size_t> serverFuncIndices;

    for (const auto& serverIndexItr : serverIndexMap) {
        auto funcName = serverIndexItr.first;
        auto serverDriverItr = serverDriverInfo.find(funcName);
        MW_REQUIRE(serverDriverItr != serverDriverInfo.end(), "Invalid rpc catalog info.");

        auto filterNameVec = server_filter_bus_.GetFilterNameVec(funcName);

        for (const auto& item : serverIndexItr.second) {
            auto it = serverFuncIndices.find(funcName);

            if (it != serverFuncIndices.end()) {
                serverInfoTable[it->second][1] += "\n" + item->info.module_name;
            } else {
                serverInfoTable.push_back({std::string(funcName), item->info.module_name,
                                           ibmw::common::util::JoinVec(serverDriverItr->second, ","),
                                           ibmw::common::util::JoinVec(filterNameVec, ",")});
                serverFuncIndices.emplace(funcName, serverInfoTable.size() - 1);
            }
        }
    }

    std::vector<std::string> rpcDriverNameVec;
    rpcDriverNameVec.reserve(rpc_driver_vec_.size());
    for (const auto& item : rpc_driver_vec_) {
        rpcDriverNameVec.emplace_back(item->Name());
    }

    auto rpcClientFilterNameVec = client_filter_bus_.GetAllFiltersName();
    auto rpcServerFilterNameVec = server_filter_bus_.GetAllFiltersName();

    std::string rpcSummary;
    rpcSummary +=
        "  drivers: " + (rpcDriverNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(rpcDriverNameVec, ", ")) +
        "\n";
    rpcSummary +=
        "  client filters: " +
        (rpcClientFilterNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(rpcClientFilterNameVec, ", ")) + "\n";
    rpcSummary +=
        "  server filters: " +
        (rpcServerFilterNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(rpcServerFilterNameVec, ", ")) + "\n";

    // Append client table if non-empty
    if (clientInfoTable.size() > 1) {
        rpcSummary += "  clients:\n" + ibmw::common::util::FormatTree(clientInfoTable, true, "    ");
    }
    // Append server table if non-empty
    if (serverInfoTable.size() > 1) {
        rpcSummary += "  servers:\n" + ibmw::common::util::FormatTree(serverInfoTable, true, "    ");
    }

    std::list<std::pair<std::string, std::string>> report{{"RPC", rpcSummary}};

    for (const auto& driverPtr : used_rpc_driver_vec_) {
        report.splice(report.end(), driverPtr->GenInitializationReport());
    }

    return report;
}

void ServiceDispatcher::RegisterRpcDriver(std::unique_ptr<ServiceDriver>&& rpcDriverPtr)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    rpc_driver_vec_.emplace_back(std::move(rpcDriverPtr));
}

void ServiceDispatcher::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_executor_func_ = getExecutorFunc;
}

const ServiceAccess& ServiceDispatcher::GetRpcAccess(const util::ModuleDetailInfo& moduleInfo)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    auto itr = service_access_map_.find(moduleInfo.module_name);
    if (itr != service_access_map_.end()) {
        return *(itr->second);
    }

    auto emplaceRet = service_access_map_.emplace(
        moduleInfo.module_name, std::make_unique<ServiceAccess>(moduleInfo.pkg_path, moduleInfo.module_name,
                                                                service_driver_dispatcher_, passed_context_meta_keys_));
    return *(emplaceRet.first->second);
}

void ServiceDispatcher::RegisterClientFilter(std::string_view name, FrameworkAsyncRpcFilter&& filter)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    client_filter_bus_.RegisterFilter(name, std::move(filter));
}

void ServiceDispatcher::RegisterServerFilter(std::string_view name, FrameworkAsyncRpcFilter&& filter)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    server_filter_bus_.RegisterFilter(name, std::move(filter));
}

const ServiceDriverDispatcher& ServiceDispatcher::GetServiceDriverDispatcher() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    return service_driver_dispatcher_;
}

const FrameworkAsyncRpcFilterBus& ServiceDispatcher::GetClientFilterBus() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    return client_filter_bus_;
}

const FrameworkAsyncRpcFilterBus& ServiceDispatcher::GetServerFilterBus() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    return server_filter_bus_;
}

void ServiceDispatcher::AddPassedContextMetaKeys(const std::unordered_set<std::string>& keys)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    passed_context_meta_keys_.insert(keys.begin(), keys.end());
}

const ServiceCatalog* ServiceDispatcher::GetServiceCatalog() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return service_catalog_ptr_.get();
}

const std::vector<ServiceDriver*>& ServiceDispatcher::GetUsedRpcDriver() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return used_rpc_driver_vec_;
}

void ServiceDispatcher::RegisterInProcessServiceDriver()
{
    std::unique_ptr<ServiceDriver> localRpcDriverPtr = std::make_unique<InProcessServiceDriver>();

    static_cast<InProcessServiceDriver*>(localRpcDriverPtr.get())->SetLogger(logger_ptr_);

    static_cast<InProcessServiceDriver*>(localRpcDriverPtr.get())->RegisterGetExecutorFunc(get_executor_func_);

    RegisterRpcDriver(std::move(localRpcDriverPtr));
}

} // namespace ibmw::runtime::core::service
