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
        for (const auto& client_options : rhs.clients_options) {
            Node client_options_node;
            client_options_node["func_name"] = client_options.func_name;
            client_options_node["qos"] = client_options.qos;
            client_options_node["remapping_rule"] = client_options.remapping_rule;

            node["clients"].push_back(client_options_node);
        }

        node["servers"] = YAML::Node();
        for (const auto& server_options : rhs.servers_options) {
            Node server_options_node;
            server_options_node["func_name"] = server_options.func_name;
            server_options_node["qos"] = server_options.qos;
            server_options_node["remapping_rule"] = server_options.remapping_rule;

            node["servers"].push_back(server_options_node);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["timeout_executor"]) {
            rhs.timeout_executor = node["timeout_executor"].as<std::string>();
        }

        if (node["clients"] && node["clients"].IsSequence()) {
            for (const auto& client_options_node : node["clients"]) {
                auto client_options =
                    Options::ClientOptions{.func_name = client_options_node["func_name"].as<std::string>()};

                if (client_options_node["qos"]) {
                    client_options.qos = client_options_node["qos"].as<Options::QosOptions>();
                }

                if (client_options_node["remapping_rule"]) {
                    client_options.remapping_rule = client_options_node["remapping_rule"].as<std::string>();
                }
                rhs.clients_options.emplace_back(std::move(client_options));
            }
        }

        if (node["servers"] && node["servers"].IsSequence()) {
            for (const auto& server_options_node : node["servers"]) {
                auto server_options =
                    Options::ServerOptions{.func_name = server_options_node["func_name"].as<std::string>()};

                if (server_options_node["qos"]) {
                    server_options.qos = server_options_node["qos"].as<Options::QosOptions>();
                }

                if (server_options_node["remapping_rule"]) {
                    server_options.remapping_rule = server_options_node["remapping_rule"].as<std::string>();
                }

                rhs.servers_options.emplace_back(std::move(server_options));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::ros2_extension {

void Ros2RpcDriver::Initialize(YAML::Node options_node)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Ros2 Service driver can only be initialized once.");

    if (options_node && !options_node.IsNull()) {
        options_ = options_node.as<Options>();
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

    options_node = options_;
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

rclcpp::QoS Ros2RpcDriver::GetQos(const Options::QosOptions& qos_option)
{
    rclcpp::QoS qos(qos_option.depth);

    if (qos_option.history == "keep_last") {
        qos.keep_last(qos_option.depth);
    } else if (qos_option.history == "keep_all") {
        qos.history(rclcpp::HistoryPolicy::KeepAll);
    } else {
        qos.history(rclcpp::HistoryPolicy::SystemDefault);
    }
    if (qos_option.reliability == "reliable") {
        qos.reliability(rclcpp::ReliabilityPolicy::Reliable);
    } else if (qos_option.reliability == "best_effort") {
        qos.reliability(rclcpp::ReliabilityPolicy::BestEffort);
    } else {
        qos.reliability(rclcpp::ReliabilityPolicy::SystemDefault);
    }

    if (qos_option.durability == "volatile") {
        qos.durability(rclcpp::DurabilityPolicy::Volatile);
    } else if (qos_option.durability == "transient_local") {
        qos.durability(rclcpp::DurabilityPolicy::TransientLocal);
    } else {
        qos.durability(rclcpp::DurabilityPolicy::SystemDefault);
    }

    if (qos_option.liveliness == "automatic") {
        qos.liveliness(rclcpp::LivelinessPolicy::Automatic);
    } else if (qos_option.liveliness == "manual_by_topic") {
        qos.liveliness(rclcpp::LivelinessPolicy::ManualByTopic);
    } else {
        qos.liveliness(rclcpp::LivelinessPolicy::SystemDefault);
    }

    if (qos_option.deadline != -1) {
        qos.deadline(rclcpp::Duration::from_nanoseconds(qos_option.deadline * NS_PER_MS));
    }

    if (qos_option.lifespan != -1) {
        qos.lifespan(rclcpp::Duration::from_nanoseconds(qos_option.lifespan * NS_PER_MS));
    }

    if (qos_option.liveliness_lease_duration != -1) {
        qos.liveliness_lease_duration(
            rclcpp::Duration::from_nanoseconds(qos_option.liveliness_lease_duration * NS_PER_MS));
    }
    return qos;
}

std::string Ros2RpcDriver::GetRemappedFuncName(const std::string& input_string, const std::string& matching_rule,
                                               const std::string& remapping_rule)
{
    // in this case, means do not need to remap
    if (remapping_rule.empty()) {
        return input_string;
    }

    // in this case, means need to remap but matching rule is empty
    if (matching_rule.empty()) {
        MW_WARN("You have not set matching rule for remapping, please add 'func_name' option in yaml file.");
        return input_string;
    }

    // try to match the input string with the matching rule
    try {
        std::regex re(matching_rule);
        std::smatch match;

        // in this case, means there are no matched, return the original inoput string
        if (!std::regex_search(input_string, match, re)) {
            MW_WARN("Regex match failed, expr: {}, string: {}", matching_rule, input_string);
            return input_string;
        }

        std::string replaced_func_name = remapping_rule;
        std::regex placeholder(R"(\{(\d+)\})");
        std::smatch placeholder_match;

        std::string::const_iterator search_start(replaced_func_name.cbegin());
        while (std::regex_search(search_start, replaced_func_name.cend(), placeholder_match, placeholder)) {
            auto index = std::stoul(placeholder_match[1].str());
            if (index < match.size()) {
                replaced_func_name.replace(placeholder_match.position() + (search_start - replaced_func_name.cbegin()),
                                           placeholder_match.length(), match[index].str());
                search_start = replaced_func_name.cbegin() + placeholder_match.position() + match[index].length();
            } else {
                MW_WARN("Regex placeholder index out of range, index: {}, match size: {}", index, match.size());
                return input_string;
            }
        }
        // in ibmw, func_name must be start with "<msg_type>:/", if not, add it.
        std::string msg_type = input_string.substr(0, input_string.find('/'));
        if (replaced_func_name.find(msg_type) != 0) {
            replaced_func_name = msg_type + replaced_func_name;
        }

        MW_INFO("Ros2 func name '{}' is remapped to '{}'", input_string, replaced_func_name);
        return replaced_func_name;

    } catch (const std::exception& e) {
        MW_THROW("Regex get exception, expr: {}, string: {}, exception info: {}", matching_rule, input_string,
                 e.what());
        return input_string;
    }
}

bool Ros2RpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& service_func_wrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = service_func_wrapper.info;

        // Read QoS and Remapping rule from configuration
        // set default qos
        rclcpp::QoS qos(GetQos(Options::QosOptions()));

        std::string remapped_func_name = info.func_name;
        bool use_remapped_ros2_name = false;

        auto find_option = std::find_if(
            options_.servers_options.begin(), options_.servers_options.end(),
            [func_name = info.func_name](const Options::ServerOptions& service_option) {
                try {
                    auto real_func_name = std::string(rpc::GetFuncNameWithoutPrefix(func_name));
                    return std::regex_match(func_name.begin(), func_name.end(),
                                            std::regex(service_option.func_name, std::regex::ECMAScript)) ||
                           std::regex_match(real_func_name.begin(), real_func_name.end(),
                                            std::regex(service_option.func_name, std::regex::ECMAScript));
                } catch (const std::exception& e) {
                    MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", service_option.func_name,
                            func_name, e.what());
                    return false;
                }
            });

        if (find_option != options_.servers_options.end()) {
            qos = GetQos(find_option->qos);
            remapped_func_name =
                GetRemappedFuncName(info.func_name, find_option->func_name, find_option->remapping_rule);
            use_remapped_ros2_name = !find_option->remapping_rule.empty() && remapped_func_name != info.func_name;
        }

        auto server_key = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            if (ros2_adapter_server_map_.find(server_key) != ros2_adapter_server_map_.end()) {
                MW_WARN("Service '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                        info.func_name, info.module_name, info.pkg_path);
                return false;
            }

            auto ros2_func_name = GetRealRosFuncName(remapped_func_name, !use_remapped_ros2_name);

            auto ros2_adapter_server_ptr = std::make_shared<Ros2AdapterServer>(
                ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle(), service_func_wrapper,
                ros2_func_name, qos);
            ros2_node_ptr_->get_node_services_interface()->add_service(
                std::dynamic_pointer_cast<rclcpp::ServiceBase>(ros2_adapter_server_ptr), nullptr);

            ros2_adapter_server_map_.emplace(server_key, ros2_adapter_server_ptr);

            MW_INFO("Service '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                    info.func_name, info.module_name, ros2_func_name);

            return true;
        }

        // Messages without ros2 type prefix
        if (ros2_adapter_wrapper_server_map_.find(server_key) != ros2_adapter_wrapper_server_map_.end()) {
            MW_WARN("Service '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                    info.func_name, info.module_name, info.pkg_path);
            return false;
        }

        auto ros2_func_name = GetRealRosFuncName(remapped_func_name, !use_remapped_ros2_name);

        auto ros2_adapter_wrapper_server_ptr = std::make_shared<Ros2AdapterWrapperServer>(
            ros2_node_ptr_->get_node_base_interface()->get_shared_rcl_node_handle(), service_func_wrapper,
            ros2_func_name, qos);
        ros2_node_ptr_->get_node_services_interface()->add_service(
            std::dynamic_pointer_cast<rclcpp::ServiceBase>(ros2_adapter_wrapper_server_ptr), nullptr);

        ros2_adapter_wrapper_server_map_.emplace(server_key, ros2_adapter_wrapper_server_ptr);

        MW_INFO("Service '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                info.func_name, info.module_name, ros2_func_name);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool Ros2RpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& client_func_wrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = client_func_wrapper.info;

        // set default qos
        rclcpp::QoS qos(GetQos(Options::QosOptions()));

        std::string remapped_func_name = info.func_name;
        bool use_remapped_ros2_name = false;

        auto find_option =
            std::find_if(options_.clients_options.begin(), options_.clients_options.end(),
                         [func_name = info.func_name](const Options::ClientOptions& client_option) {
                             try {
                                 auto real_func_name = std::string(rpc::GetFuncNameWithoutPrefix(func_name));
                                 return std::regex_match(func_name.begin(), func_name.end(),
                                                         std::regex(client_option.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(real_func_name.begin(), real_func_name.end(),
                                                         std::regex(client_option.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         client_option.func_name, func_name, e.what());
                                 return false;
                             }
                         });

        if (find_option != options_.clients_options.end()) {
            qos = GetQos(find_option->qos);
            remapped_func_name =
                GetRemappedFuncName(info.func_name, find_option->func_name, find_option->remapping_rule);
            use_remapped_ros2_name = !find_option->remapping_rule.empty() && remapped_func_name != info.func_name;
        }

        auto client_key = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            if (ros2_adapter_client_map_.find(client_key) != ros2_adapter_client_map_.end()) {
                MW_WARN("Client '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                        info.func_name, info.module_name, info.pkg_path);
                return false;
            }

            auto ros2_func_name = GetRealRosFuncName(remapped_func_name, !use_remapped_ros2_name);

            auto ros2_adapter_client_ptr = std::make_shared<Ros2AdapterClient>(
                ros2_node_ptr_->get_node_base_interface().get(), ros2_node_ptr_->get_node_graph_interface(),
                client_func_wrapper, ros2_func_name, qos, timeout_executor_);
            ros2_node_ptr_->get_node_services_interface()->add_client(
                std::dynamic_pointer_cast<rclcpp::ClientBase>(ros2_adapter_client_ptr), nullptr);

            ros2_adapter_client_map_.emplace(client_key, ros2_adapter_client_ptr);

            MW_INFO("Client '{}' is registered to ros2 service driver, module '{}', ros2 func name is '{}'",
                    info.func_name, info.module_name, ros2_func_name);

            return true;
        }

        // Messages without ros2 type prefix
        if (ros2_adapter_wrapper_client_map_.find(client_key) != ros2_adapter_wrapper_client_map_.end()) {
            MW_WARN("Client '{}' is registered repeatedly in ros2 service driver, module '{}', lib path '{}'",
                    info.func_name, info.module_name, info.pkg_path);
            return false;
        }

        auto ros2_func_name = GetRealRosFuncName(remapped_func_name, !use_remapped_ros2_name);

        auto ros2_adapter_wrapper_client_ptr = std::make_shared<Ros2AdapterWrapperClient>(
            ros2_node_ptr_->get_node_base_interface().get(), ros2_node_ptr_->get_node_graph_interface(),
            client_func_wrapper, ros2_func_name, qos, timeout_executor_);
        ros2_node_ptr_->get_node_services_interface()->add_client(
            std::dynamic_pointer_cast<rclcpp::ClientBase>(ros2_adapter_wrapper_client_ptr), nullptr);

        ros2_adapter_wrapper_client_map_.emplace(client_key, ros2_adapter_wrapper_client_ptr);

        MW_INFO("Client '{}' is registered to ros2 service driver, ros2 func name is '{}'", info.func_name,
                ros2_func_name);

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
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& client_call_wrapper_ptr) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        namespace util = ibmw::common::util;

        const auto& info = client_call_wrapper_ptr->info;

        // Check ctx
        auto to_addr = client_call_wrapper_ptr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_TO_ADDR);
        if (!to_addr.empty()) {
            auto url = util::ParseUrl<std::string_view>(to_addr);
            if (url) {
                if (url->protocol != Name()) [[unlikely]] {
                    MW_WARN("Invalid addr: {}", to_addr);
                    CallResultCallback(*client_call_wrapper_ptr,
                                       ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                    return;
                }
            }
        }

        auto client_key = std::string(info.module_name) + ":" + std::string(info.func_name);

        // Messages with ros2 type prefix
        if (CheckRosFunc(info.func_name)) {
            auto finditr = ros2_adapter_client_map_.find(client_key);
            if (finditr == ros2_adapter_client_map_.end()) {
                MW_WARN("Client '{}' unregistered in ros2 service driver, module '{}', lib path '{}'", info.func_name,
                        info.module_name, info.pkg_path);

                CallResultCallback(*client_call_wrapper_ptr,
                                   ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                return;
            }

            if (!(finditr->second->service_is_ready())) {
                MW_WARN("Ros2 service '{}' not ready, module '{}', lib path '{}'", info.func_name, info.module_name,
                        info.pkg_path);

                CallResultCallback(*client_call_wrapper_ptr,
                                   ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                return;
            }

            finditr->second->Call(client_call_wrapper_ptr);
            return;
        }

        // Messages without ros2 type prefix
        auto finditr = ros2_adapter_wrapper_client_map_.find(client_key);
        if (finditr == ros2_adapter_wrapper_client_map_.end()) {
            MW_WARN("Client '{}' unregistered in ros2 service driver, module '{}', lib path '{}'", info.func_name,
                    info.module_name, info.pkg_path);

            CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        if (!(finditr->second->service_is_ready())) {
            MW_WARN("Ros2 service '{}' not ready, module '{}', lib path '{}'", info.func_name, info.module_name,
                    info.pkg_path);

            CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        finditr->second->Call(client_call_wrapper_ptr);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void Ros2RpcDriver::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& get_executor_func)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = get_executor_func;
}

std::list<std::pair<std::string, std::string>> Ros2RpcDriver::GenInitializationReport() const noexcept
{
    std::vector<std::vector<std::string>> ros2_rpc_driver_srv_info_table = {{"func name", "ros2 func name"}};

    for (const auto& item : ros2_adapter_server_map_) {
        std::vector<std::string> cur_func_info(INFO_TABLE_COLUMNS);
        cur_func_info[0] = item.first;
        cur_func_info[1] = item.second->get_service_name();

        ros2_rpc_driver_srv_info_table.emplace_back(std::move(cur_func_info));
    }

    for (const auto& item : ros2_adapter_wrapper_server_map_) {
        std::vector<std::string> cur_func_info(INFO_TABLE_COLUMNS);
        cur_func_info[0] = item.first;
        cur_func_info[1] = item.second->get_service_name();

        ros2_rpc_driver_srv_info_table.emplace_back(std::move(cur_func_info));
    }

    std::vector<std::vector<std::string>> ros2_rpc_driver_cli_info_table = {{"func name", "ros2 func name"}};

    for (const auto& item : ros2_adapter_client_map_) {
        std::vector<std::string> cur_func_info(INFO_TABLE_COLUMNS);
        cur_func_info[0] = item.first;
        cur_func_info[1] = item.second->get_service_name();

        ros2_rpc_driver_cli_info_table.emplace_back(std::move(cur_func_info));
    }

    for (const auto& item : ros2_adapter_wrapper_client_map_) {
        std::vector<std::string> cur_func_info(INFO_TABLE_COLUMNS);
        cur_func_info[0] = item.first;
        cur_func_info[1] = item.second->get_service_name();

        ros2_rpc_driver_cli_info_table.emplace_back(std::move(cur_func_info));
    }

    std::list<std::pair<std::string, std::string>> report{
        {"ROS2 RPC Servers", ibmw::common::util::FormatTree(ros2_rpc_driver_srv_info_table)},
        {"ROS2 RPC Clients", ibmw::common::util::FormatTree(ros2_rpc_driver_cli_info_table)},
    };

    return report;
}

} // namespace ibmw::extensions::ros2_extension
