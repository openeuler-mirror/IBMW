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

#include "ros2_ext/ros2_rpc_driver.h"

#include <regex>

#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "base/url_parser.h"

namespace {
constexpr int64_t NS_PER_MS = 1000000;
// Columns of the initialization report table: func name, ros2 func name.
constexpr size_t INFO_TABLE_COLUMNS = 2;
} // namespace

namespace YAML {

template <>
struct convert<ibmw::extensions::ros2_extension::Ros2RpcDriver::Options::QosOptions> {
    using Options = ibmw::extensions::ros2_extension::Ros2RpcDriver::Options::QosOptions;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["history"] = rhs.history;
        node["depth"] = rhs.depth;
        node["reliability"] = rhs.reliability;
        node["durability"] = rhs.durability;
        node["lifespan"] = rhs.lifespan;
        node["deadline"] = rhs.deadline;
        node["liveliness"] = rhs.liveliness;
        node["liveliness_lease_duration"] = rhs.liveliness_lease_duration;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["history"]) {
            rhs.history = node["history"].as<std::string>();
        }

        if (node["depth"]) {
            rhs.depth = node["depth"].as<int>();
        }

        if (node["reliability"]) {
            rhs.reliability = node["reliability"].as<std::string>();
        }

        if (node["durability"]) {
            rhs.durability = node["durability"].as<std::string>();
        }

        if (node["lifespan"]) {
            rhs.lifespan = node["lifespan"].as<int>();
        }

        if (node["deadline"]) {
            rhs.deadline = node["deadline"].as<int>();
        }

        if (node["liveliness"]) {
            rhs.liveliness = node["liveliness"].as<std::string>();
        }

        if (node["liveliness_lease_duration"]) {
            rhs.liveliness_lease_duration = node["liveliness_lease_duration"].as<int>();
        }

        return true;
    }
};

template <>
struct convert<ibmw::extensions::ros2_extension::Ros2RpcDriver::Options> {
    using Options = ibmw::extensions::ros2_extension::Ros2RpcDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["timeout_executor"] = rhs.timeout_executor;

        node["clients"] = YAML::Node();
        for (const auto& clientOptions : rhs.clients_options) {
            Node clientOptionsNode;
            clientOptionsNode["func_name"] = clientOptions.func_name;
            clientOptionsNode["qos"] = clientOptions.qos;
            clientOptionsNode["remapping_rule"] = clientOptions.remapping_rule;

            node["clients"].push_back(clientOptionsNode);
        }

        node["servers"] = YAML::Node();
        for (const auto& serverOptions : rhs.servers_options) {
            Node serverOptionsNode;
            serverOptionsNode["func_name"] = serverOptions.func_name;
            serverOptionsNode["qos"] = serverOptions.qos;
            serverOptionsNode["remapping_rule"] = serverOptions.remapping_rule;

            node["servers"].push_back(serverOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["timeout_executor"]) {
            rhs.timeout_executor = node["timeout_executor"].as<std::string>();
        }

        if (node["clients"] && node["clients"].IsSequence()) {
            for (const auto& clientOptionsNode : node["clients"]) {
                auto clientOptions =
                    Options::ClientOptions{.func_name = clientOptionsNode["func_name"].as<std::string>()};

                if (clientOptionsNode["qos"]) {
                    clientOptions.qos = clientOptionsNode["qos"].as<Options::QosOptions>();
                }

                if (clientOptionsNode["remapping_rule"]) {
                    clientOptions.remapping_rule = clientOptionsNode["remapping_rule"].as<std::string>();
                }
                rhs.clients_options.emplace_back(std::move(clientOptions));
            }
        }

        if (node["servers"] && node["servers"].IsSequence()) {
            for (const auto& serverOptionsNode : node["servers"]) {
                auto serverOptions =
                    Options::ServerOptions{.func_name = serverOptionsNode["func_name"].as<std::string>()};

                if (serverOptionsNode["qos"]) {
                    serverOptions.qos = serverOptionsNode["qos"].as<Options::QosOptions>();
                }

                if (serverOptionsNode["remapping_rule"]) {
                    serverOptions.remapping_rule = serverOptionsNode["remapping_rule"].as<std::string>();
                }

                rhs.servers_options.emplace_back(std::move(serverOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::ros2_extension {

void Ros2RpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Ros2 Service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    if (!options_.timeout_executor.empty()) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

        timeout_executor_ = get_executor_func_(options_.timeout_executor);

        MW_REQUIRE(timeout_executor_, "Get timeout executor '{}' failed.", options_.timeout_executor);

        MW_TRACE("Ros service driver enable the timeout function, use '{}' as timeout executor.",
                 options_.timeout_executor);
    } else {
        MW_TRACE("Ros service driver does not enable the timeout function.");
    }

    optionsNode = options_;
}

void Ros2RpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (auto& itr : ros2_adapter_client_map_) {
        itr.second->Start();
    }

    for (auto& itr : ros2_adapter_server_map_) {
        itr.second->Start();
    }

    for (auto& itr : ros2_adapter_wrapper_client_map_) {
        itr.second->Start();
    }

    for (auto& itr : ros2_adapter_wrapper_server_map_) {
        itr.second->Start();
    }
}

void Ros2RpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    for (auto& itr : ros2_adapter_client_map_) {
        itr.second->Shutdown();
    }

    for (auto& itr : ros2_adapter_server_map_) {
        itr.second->Shutdown();
    }

    for (auto& itr : ros2_adapter_wrapper_client_map_) {
        itr.second->Shutdown();
    }

    for (auto& itr : ros2_adapter_wrapper_server_map_) {
        itr.second->Shutdown();
    }

    ros2_adapter_client_map_.clear();
    ros2_adapter_server_map_.clear();
    ros2_adapter_wrapper_client_map_.clear();
    ros2_adapter_wrapper_server_map_.clear();

    ros2_node_ptr_.reset();
}

rclcpp::QoS Ros2RpcDriver::GetQos(const Options::QosOptions& qosOption)
{
    rclcpp::QoS qos(qosOption.depth);

    if (qosOption.history == "keep_last") {
        qos.keep_last(qosOption.depth);
    } else if (qosOption.history == "keep_all") {
        qos.history(rclcpp::HistoryPolicy::KeepAll);
    } else {
        qos.history(rclcpp::HistoryPolicy::SystemDefault);
    }
    if (qosOption.reliability == "reliable") {
        qos.reliability(rclcpp::ReliabilityPolicy::Reliable);
    } else if (qosOption.reliability == "best_effort") {
        qos.reliability(rclcpp::ReliabilityPolicy::BestEffort);
    } else {
        qos.reliability(rclcpp::ReliabilityPolicy::SystemDefault);
    }

    if (qosOption.durability == "volatile") {
        qos.durability(rclcpp::DurabilityPolicy::Volatile);
    } else if (qosOption.durability == "transient_local") {
        qos.durability(rclcpp::DurabilityPolicy::TransientLocal);
    } else {
        qos.durability(rclcpp::DurabilityPolicy::SystemDefault);
    }

    if (qosOption.liveliness == "automatic") {
        qos.liveliness(rclcpp::LivelinessPolicy::Automatic);
    } else if (qosOption.liveliness == "manual_by_topic") {
        qos.liveliness(rclcpp::LivelinessPolicy::ManualByTopic);
    } else {
        qos.liveliness(rclcpp::LivelinessPolicy::SystemDefault);
    }

    if (qosOption.deadline != -1) {
        qos.deadline(rclcpp::Duration::from_nanoseconds(qosOption.deadline * NS_PER_MS));
    }

    if (qosOption.lifespan != -1) {
        qos.lifespan(rclcpp::Duration::from_nanoseconds(qosOption.lifespan * NS_PER_MS));
    }

    if (qosOption.liveliness_lease_duration != -1) {
        qos.liveliness_lease_duration(
            rclcpp::Duration::from_nanoseconds(qosOption.liveliness_lease_duration * NS_PER_MS));
    }
    return qos;
}

std::string Ros2RpcDriver::GetRemappedFuncName(const std::string& inputString, const std::string& matchingRule,
                                               const std::string& remappingRule)
{
    // in this case, means do not need to remap
    if (remappingRule.empty()) {
        return inputString;
    }

    // in this case, means need to remap but matching rule is empty
    if (matchingRule.empty()) {
        MW_WARN("You have not set matching rule for remapping, please add 'func_name' option in yaml file.");
        return inputString;
    }

    // try to match the input string with the matching rule
    try {
        std::regex re(matchingRule);
        std::smatch match;

        // in this case, means there are no matched, return the original inoput string
        if (!std::regex_search(inputString, match, re)) {
            MW_WARN("Regex match failed, expr: {}, string: {}", matchingRule, inputString);
            return inputString;
        }

        std::string replacedFuncName = remappingRule;
        std::regex placeholder(R"(\{(\d+)\})");
        std::smatch placeholderMatch;

        std::string::const_iterator searchStart(replacedFuncName.cbegin());
        while (std::regex_search(searchStart, replacedFuncName.cend(), placeholderMatch, placeholder)) {
            auto index = std::stoul(placeholderMatch[1].str());
            if (index < match.size()) {
                replacedFuncName.replace(placeholderMatch.position() + (searchStart - replacedFuncName.cbegin()),
                                         placeholderMatch.length(), match[index].str());
                searchStart = replacedFuncName.cbegin() + placeholderMatch.position() + match[index].length();
            } else {
                MW_WARN("Regex placeholder index out of range, index: {}, match size: {}", index, match.size());
                return inputString;
            }
        }
        // in ibmw, func_name must be start with "<msg_type>:/", if not, add it.
        std::string msgType = inputString.substr(0, inputString.find('/'));
        if (replacedFuncName.find(msgType) != 0) {
            replacedFuncName = msgType + replacedFuncName;
        }

        MW_INFO("Ros2 func name '{}' is remapped to '{}'", inputString, replacedFuncName);
        return replacedFuncName;
    } catch (const std::exception& e) {
        MW_THROW("Regex get exception, expr: {}, string: {}, exception info: {}", matchingRule, inputString, e.what());
        return inputString;
    }
}

bool Ros2RpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = serviceFuncWrapper.info;

        // Read QoS and Remapping rule from configuration
        // set default qos
        rclcpp::QoS qos(GetQos(Options::QosOptions()));

        std::string remappedFuncName = info.func_name;
        bool useRemappedRos2Name = false;

        auto findOption =
            std::find_if(options_.servers_options.begin(), options_.servers_options.end(),
                         [funcName = info.func_name](const Options::ServerOptions& serviceOption) {
                             try {
                                 auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                                 return std::regex_match(funcName.begin(), funcName.end(),
                                                         std::regex(serviceOption.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(realFuncName.begin(), realFuncName.end(),
                                                         std::regex(serviceOption.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         serviceOption.func_name, funcName, e.what());
                                 return false;
                             }
                         });

        if (findOption != options_.servers_options.end()) {
            qos = GetQos(findOption->qos);
            remappedFuncName = GetRemappedFuncName(info.func_name, findOption->func_name, findOption->remapping_rule);
            useRemappedRos2Name = !findOption->remapping_rule.empty() && remappedFuncName != info.func_name;
        }

        auto serverKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            if (ros2_adapter_server_map_.find(serverKey) != ros2_adapter_server_map_.end()) {
                MW_WARN("Service '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                        info.func_name, info.module_name, info.pkg_path);
                return false;
            }

            auto ros2FuncName = GetRealRosFuncName(remappedFuncName, !useRemappedRos2Name);

            auto ros2AdapterServerPtr = std::make_shared<Ros2AdapterServer>(
                ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle(), serviceFuncWrapper,
                ros2FuncName, qos);
            ros2_node_ptr_->get_node_services_interface()->add_service(
                std::dynamic_pointer_cast<rclcpp::ServiceBase>(ros2AdapterServerPtr), nullptr);

            ros2_adapter_server_map_.emplace(serverKey, ros2AdapterServerPtr);

            MW_INFO("Service '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                    info.func_name, info.module_name, ros2FuncName);

            return true;
        }

        // Messages without ros2 type prefix
        if (ros2_adapter_wrapper_server_map_.find(serverKey) != ros2_adapter_wrapper_server_map_.end()) {
            MW_WARN("Service '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                    info.func_name, info.module_name, info.pkg_path);
            return false;
        }

        auto ros2FuncName = GetRealRosFuncName(remappedFuncName, !useRemappedRos2Name);

        auto ros2AdapterWrapperServerPtr = std::make_shared<Ros2AdapterWrapperServer>(
            ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle(), serviceFuncWrapper, ros2FuncName,
            qos);
        ros2_node_ptr_->get_node_services_interface()->add_service(
            std::dynamic_pointer_cast<rclcpp::ServiceBase>(ros2AdapterWrapperServerPtr), nullptr);

        ros2_adapter_wrapper_server_map_.emplace(serverKey, ros2AdapterWrapperServerPtr);

        MW_INFO("Service '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                info.func_name, info.module_name, ros2FuncName);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool Ros2RpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = clientFuncWrapper.info;

        // set default qos
        rclcpp::QoS qos(GetQos(Options::QosOptions()));

        std::string remappedFuncName = info.func_name;
        bool useRemappedRos2Name = false;

        auto findOption =
            std::find_if(options_.clients_options.begin(), options_.clients_options.end(),
                         [funcName = info.func_name](const Options::ClientOptions& clientOption) {
                             try {
                                 auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                                 return std::regex_match(funcName.begin(), funcName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(realFuncName.begin(), realFuncName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         clientOption.func_name, funcName, e.what());
                                 return false;
                             }
                         });

        if (findOption != options_.clients_options.end()) {
            qos = GetQos(findOption->qos);
            remappedFuncName = GetRemappedFuncName(info.func_name, findOption->func_name, findOption->remapping_rule);
            useRemappedRos2Name = !findOption->remapping_rule.empty() && remappedFuncName != info.func_name;
        }

        auto clientKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            if (ros2_adapter_client_map_.find(clientKey) != ros2_adapter_client_map_.end()) {
                MW_WARN("Client '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                        info.func_name, info.module_name, info.pkg_path);
                return false;
            }

            auto ros2FuncName = GetRealRosFuncName(remappedFuncName, !useRemappedRos2Name);

            auto ros2AdapterClientPtr = std::make_shared<Ros2AdapterClient>(
                ros2_node_ptr_->get_node_base_interface().get(), ros2_node_ptr_->get_node_graph_interface(),
                clientFuncWrapper, ros2FuncName, qos, timeout_executor_);
            ros2_node_ptr_->get_node_services_interface()->add_client(
                std::dynamic_pointer_cast<rclcpp::ClientBase>(ros2AdapterClientPtr), nullptr);

            ros2_adapter_client_map_.emplace(clientKey, ros2AdapterClientPtr);

            MW_INFO("Client '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                    info.func_name, info.module_name, ros2FuncName);

            return true;
        }

        // Messages without ros2 type prefix
        if (ros2_adapter_wrapper_client_map_.find(clientKey) != ros2_adapter_wrapper_client_map_.end()) {
            MW_WARN("Client '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                    info.func_name, info.module_name, info.pkg_path);
            return false;
        }

        auto ros2FuncName = GetRealRosFuncName(remappedFuncName, !useRemappedRos2Name);

        auto ros2AdapterWrapperClientPtr = std::make_shared<Ros2AdapterWrapperClient>(
            ros2_node_ptr_->get_node_base_interface().get(), ros2_node_ptr_->get_node_graph_interface(),
            clientFuncWrapper, ros2FuncName, qos, timeout_executor_);
        ros2_node_ptr_->get_node_services_interface()->add_client(
            std::dynamic_pointer_cast<rclcpp::ClientBase>(ros2AdapterWrapperClientPtr), nullptr);

        ros2_adapter_wrapper_client_map_.emplace(clientKey, ros2AdapterWrapperClientPtr);

        MW_INFO("Client '{}' is registered to ros2 service driver, ros2 func name is '{}'", info.func_name,
                ros2FuncName);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool Ros2RpcDriver::IsClientReady(std::string_view module, std::string_view function) const noexcept
{
    try {
        const auto key = std::string(module) + ":" + std::string(function);
        if (state_.load() != State::kStart) {
            return false;
        }
        if (CheckRosFunc(function)) {
            const auto it = ros2_adapter_client_map_.find(key);
            return it != ros2_adapter_client_map_.end() && it->second->service_is_ready();
        }
        const auto it = ros2_adapter_wrapper_client_map_.find(key);
        return it != ros2_adapter_wrapper_client_map_.end() && it->second->service_is_ready();
    } catch (...) {
        return false;
    }
}

void Ros2RpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        namespace util = ibmw::common::util;

        const auto& info = clientCallWrapperPtr->info;

        // Check ctx
        auto toAddr = clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_TO_ADDR);
        if (!toAddr.empty()) {
            auto url = util::ParseUrl<std::string_view>(toAddr);
            if (url) {
                if (url->protocol != Name()) [[unlikely]] {
                    MW_WARN("Invalid addr: {}", toAddr);
                    CallResultCallback(*clientCallWrapperPtr,
                                       ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                    return;
                }
            }
        }

        auto clientKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            auto finditr = ros2_adapter_client_map_.find(clientKey);
            if (finditr == ros2_adapter_client_map_.end()) {
                MW_WARN("Client '{}' unregistered in ros2 service driver, module '{}', lib path '{}'", info.func_name,
                        info.module_name, info.pkg_path);

                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                return;
            }

            if (!(finditr->second->service_is_ready())) {
                MW_WARN("Ros2 service '{}' not ready, module '{}', lib path '{}'", info.func_name, info.module_name,
                        info.pkg_path);

                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                return;
            }

            finditr->second->Call(clientCallWrapperPtr);
            return;
        }

        // Messages without ros2 type prefix
        auto finditr = ros2_adapter_wrapper_client_map_.find(clientKey);
        if (finditr == ros2_adapter_wrapper_client_map_.end()) {
            MW_WARN("Client '{}' unregistered in ros2 service driver, module '{}', lib path '{}'", info.func_name,
                    info.module_name, info.pkg_path);

            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        if (!(finditr->second->service_is_ready())) {
            MW_WARN("Ros2 service '{}' not ready, module '{}', lib path '{}'", info.func_name, info.module_name,
                    info.pkg_path);

            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        finditr->second->Call(clientCallWrapperPtr);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void Ros2RpcDriver::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = getExecutorFunc;
}

std::list<std::pair<std::string, std::string>> Ros2RpcDriver::GenInitializationReport() const noexcept
{
    std::vector<std::vector<std::string>> ros2RpcDriverSrvInfoTable = {{"func name", "ros2 func name"}};

    for (const auto& item : ros2_adapter_server_map_) {
        std::vector<std::string> curFuncInfo(INFO_TABLE_COLUMNS);
        curFuncInfo[0] = item.first;
        curFuncInfo[1] = item.second->get_service_name();

        ros2RpcDriverSrvInfoTable.emplace_back(std::move(curFuncInfo));
    }

    for (const auto& item : ros2_adapter_wrapper_server_map_) {
        std::vector<std::string> curFuncInfo(INFO_TABLE_COLUMNS);
        curFuncInfo[0] = item.first;
        curFuncInfo[1] = item.second->get_service_name();

        ros2RpcDriverSrvInfoTable.emplace_back(std::move(curFuncInfo));
    }

    std::vector<std::vector<std::string>> ros2RpcDriverCliInfoTable = {{"func name", "ros2 func name"}};

    for (const auto& item : ros2_adapter_client_map_) {
        std::vector<std::string> curFuncInfo(INFO_TABLE_COLUMNS);
        curFuncInfo[0] = item.first;
        curFuncInfo[1] = item.second->get_service_name();

        ros2RpcDriverCliInfoTable.emplace_back(std::move(curFuncInfo));
    }

    for (const auto& item : ros2_adapter_wrapper_client_map_) {
        std::vector<std::string> curFuncInfo(INFO_TABLE_COLUMNS);
        curFuncInfo[0] = item.first;
        curFuncInfo[1] = item.second->get_service_name();

        ros2RpcDriverCliInfoTable.emplace_back(std::move(curFuncInfo));
    }

    std::list<std::pair<std::string, std::string>> report{
        {"ROS2 RPC Servers", ibmw::common::util::FormatTree(ros2RpcDriverSrvInfoTable)},
        {"ROS2 RPC Clients", ibmw::common::util::FormatTree(ros2RpcDriverCliInfoTable)},
    };

    return report;
}

} // namespace ibmw::extensions::ros2_extension
