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

#include "ros2_ext/ros2_adapter_rpc_client.h"

#include <utility>
#include "cpp/service/rpc_status.h"
#include "cpp/util/buffer.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver_tools.h"
#include "ros2_ext/global.h"

#include "ros2_ext_proto/srv/ros_rpc_wrapper.hpp"

namespace ibmw::extensions::ros2_extension {

Ros2AdapterClient::Ros2AdapterClient(rclcpp::node_interfaces::NodeBaseInterface* node_base,
                                     rclcpp::node_interfaces::NodeGraphInterface::SharedPtr node_graph,
                                     const runtime::core::service::ClientFuncWrapper& client_func_wrapper,
                                     const std::string& real_ros2_func_name, const rclcpp::QoS& qos,
                                     ibmw::executor::ExecutorHandle timeout_executor)
    : rclcpp::ClientBase(node_base, std::move(node_graph)),
      client_func_wrapper_(client_func_wrapper),
      real_ros2_func_name_(real_ros2_func_name)
{
    rcl_client_options_t client_options = rcl_client_get_default_options();
    client_options.qos = qos.get_rmw_qos_profile();

    rcl_ret_t ret = rcl_client_init(
        this->get_client_handle().get(), this->get_rcl_node_handle(),
        static_cast<const rosidl_service_type_support_t*>(client_func_wrapper_.info.custom_type_support_ptr),
        real_ros2_func_name_.c_str(), &client_options);
    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rcl_node_handle = this->get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rcl_node_handle),
                                                 rcl_node_get_namespace(rcl_node_handle), true);
        }

        MW_WARN("Create ros2 client failed, func name '{}', err info: {}", client_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 client successfully, func name '{}'", client_func_wrapper_.info.func_name);
    }

    if (timeout_executor) {
        client_tool_.RegisterTimeoutExecutor(timeout_executor);
        client_tool_.RegisterTimeoutHandle([](auto&& client_call_wrapper_ptr) {
            CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });
    }

    pthread_mutexattr_t attr;
    ret = pthread_mutexattr_init(&attr);
    if (ret != 0) {
        MW_ERROR("Failed to initialize mutex attribute. Error code: {}", ret);
        return;
    }

    ret = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    if (ret != 0) {
        MW_ERROR("Failed to set mutex protocol. Error code: {}", ret);
        return;
    }

    ret = pthread_mutex_init(&rpc_client_mutex_, &attr);
    if (ret != 0) {
        MW_ERROR("Failed to initialize mutex. Error code: {}", ret);
        return;
    }
    pthread_mutexattr_destroy(&attr);
}

std::shared_ptr<void> Ros2AdapterClient::create_response()
{
    MW_TRACE("Create ros2 rsp, func name '{}'", client_func_wrapper_.info.func_name);
    return client_func_wrapper_.info.rsp_type_support_ref.CreateSharedPtr();
}

std::shared_ptr<rmw_request_id_t> Ros2AdapterClient::create_request_header()
{
    MW_TRACE("Create ros2 req header, func name '{}'", client_func_wrapper_.info.func_name);
    return std::make_shared<rmw_request_id_t>();
}

void Ros2AdapterClient::handle_response(std::shared_ptr<rmw_request_id_t> request_header,
                                        std::shared_ptr<void> response)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 rsp, func name '{}', seq num '{}'", client_func_wrapper_.info.func_name,
             request_header->sequence_number);

    pthread_mutex_lock(&rpc_client_mutex_);
    auto msg_recorder = client_tool_.GetRecord(request_header->sequence_number);
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!msg_recorder) [[unlikely]] {
        // No record is found, which means that the call has timed out. The record has been deleted after the timeout
        // process is gone.
        MW_TRACE("Can not get req id {} from recorder.", request_header->sequence_number);
        return;
    }

    auto client_call_wrapper_ptr = std::move(*msg_recorder);
    client_func_wrapper_.info.rsp_type_support_ref.Move(response.get(), client_call_wrapper_ptr->rsp_ptr);
    CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
}

void Ros2AdapterClient::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& client_call_wrapper_ptr)
{
    MW_TRACE("Invoke ros2 req, func name '{}'", client_call_wrapper_ptr->info.func_name);

    auto timeout = client_call_wrapper_ptr->ctx_ref.Timeout();
    auto record_ptr = client_call_wrapper_ptr;

    int64_t sequence_number = 0;

    pthread_mutex_lock(&rpc_client_mutex_);
    rcl_ret_t ret = rcl_send_request(get_client_handle().get(), client_call_wrapper_ptr->req_ptr, &sequence_number);

    MW_TRACE("Send ros2 req, func name '{}', seq num '{}'", client_call_wrapper_ptr->info.func_name, sequence_number);

    if (RCL_RET_OK != ret) [[unlikely]] {
        pthread_mutex_unlock(&rpc_client_mutex_);
        MW_WARN("Ros2 client send req failed, func name '{}', err info: {}", client_call_wrapper_ptr->info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
        return;
    }

    bool record_ret = client_tool_.Record(sequence_number, timeout, std::move(record_ptr));
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!record_ret) [[unlikely]] {
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }
}

Ros2AdapterWrapperClient::Ros2AdapterWrapperClient(rclcpp::node_interfaces::NodeBaseInterface* node_base,
                                                   rclcpp::node_interfaces::NodeGraphInterface::SharedPtr node_graph,
                                                   const runtime::core::service::ClientFuncWrapper& client_func_wrapper,
                                                   const std::string& real_ros2_func_name, const rclcpp::QoS& qos,
                                                   ibmw::executor::ExecutorHandle timeout_executor)
    : rclcpp::ClientBase(node_base, std::move(node_graph)),
      client_func_wrapper_(client_func_wrapper),
      real_ros2_func_name_(real_ros2_func_name)
{
    rcl_client_options_t client_options = rcl_client_get_default_options();
    client_options.qos = qos.get_rmw_qos_profile();

    rcl_ret_t ret =
        rcl_client_init(this->get_client_handle().get(), this->get_rcl_node_handle(),
                        rosidl_typesupport_cpp::get_service_type_support_handle<ros2_ext_proto::srv::RosRpcWrapper>(),
                        real_ros2_func_name_.c_str(), &client_options);
    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rcl_node_handle = this->get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rcl_node_handle),
                                                 rcl_node_get_namespace(rcl_node_handle), true);
        }

        MW_WARN("Create ros2 client failed, func name '{}', err info: {}", client_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 client successfully, func name '{}'", client_func_wrapper_.info.func_name);
    }

    if (timeout_executor) {
        client_tool_.RegisterTimeoutExecutor(timeout_executor);
        client_tool_.RegisterTimeoutHandle([](auto&& client_call_wrapper_ptr) {
            CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });
    }

    pthread_mutexattr_t attr;
    ret = pthread_mutexattr_init(&attr);
    if (ret != 0) {
        MW_ERROR("Failed to initialize mutex attribute. Error code: {}", ret);
        return;
    }
    ret = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);

    if (ret != 0) {
        MW_ERROR("Failed to set mutex protocol. Error code: {}", ret);
        return;
    }

    ret = pthread_mutex_init(&rpc_client_mutex_, &attr);
    if (ret != 0) {
        MW_ERROR("Failed to initialize mutex. Error code: {}", ret);
        return;
    }

    pthread_mutexattr_destroy(&attr);
}

std::shared_ptr<void> Ros2AdapterWrapperClient::create_response()
{
    MW_TRACE("Create ros2 rsp, func name '{}'", client_func_wrapper_.info.func_name);
    return std::make_shared<ros2_ext_proto::srv::RosRpcWrapper::Response>();
}

std::shared_ptr<rmw_request_id_t> Ros2AdapterWrapperClient::create_request_header()
{
    MW_TRACE("Create ros2 req header, func name '{}'", client_func_wrapper_.info.func_name);
    return std::make_shared<rmw_request_id_t>();
}

void Ros2AdapterWrapperClient::handle_response(std::shared_ptr<rmw_request_id_t> request_header,
                                               std::shared_ptr<void> response)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 rsp, func name '{}', seq num '{}'", client_func_wrapper_.info.func_name,
             request_header->sequence_number);

    pthread_mutex_lock(&rpc_client_mutex_);
    auto msg_recorder = client_tool_.GetRecord(request_header->sequence_number);
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!msg_recorder) [[unlikely]] {
        // No record is found, which means that the call has timed out. The record has been deleted after the timeout
        // process is gone.
        MW_TRACE("Can not get req id {} from recorder.", request_header->sequence_number);
        return;
    }

    auto client_call_wrapper_ptr = std::move(*msg_recorder);

    // Create and deserialize client rsp
    auto& wrapper_rsp = *(static_cast<ros2_ext_proto::srv::RosRpcWrapper::Response*>(response.get()));

    if (wrapper_rsp.code) {
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(wrapper_rsp.code));
        return;
    }

    ibmw_buffer_view_t buffer_view{.data = wrapper_rsp.data.data(), .len = wrapper_rsp.data.size()};

    ibmw_buffer_array_view_t buffer_array_view{.data = &buffer_view, .len = 1};

    bool deserialize_ret = client_func_wrapper_.info.rsp_type_support_ref.Deserialize(
        wrapper_rsp.serialization_type, buffer_array_view, client_call_wrapper_ptr->rsp_ptr);

    if (!deserialize_ret) {
        // Calling callback
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
        return;
    }

    CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
}

void Ros2AdapterWrapperClient::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& client_call_wrapper_ptr)
{
    MW_TRACE("Invoke ros2 req, func name '{}'", client_call_wrapper_ptr->info.func_name);

    // Check the legality of module name
    auto serialization_type = client_call_wrapper_ptr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);

    auto buffer_array_view_ptr =
        ibmw::runtime::core::service::TrySerializeReqWithCache(*client_call_wrapper_ptr, serialization_type);
    if (!buffer_array_view_ptr) [[unlikely]] {
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
        return;
    }

    // Fill wrapper_req
    const auto* buffer_array_data = buffer_array_view_ptr->Data();
    const size_t buffer_array_len = buffer_array_view_ptr->Size();
    size_t req_size = buffer_array_view_ptr->BufferSize();

    ros2_ext_proto::srv::RosRpcWrapper::Request wrapper_req;
    wrapper_req.serialization_type = serialization_type;

    auto [meta_key_vals_array, meta_key_vals_array_len] = client_call_wrapper_ptr->ctx_ref.GetMetaKeyValsArray();
    // The timeout is sent first as one extra key, value pair.
    constexpr size_t TIMEOUT_META_STRINGS = 2;
    wrapper_req.context.reserve(meta_key_vals_array_len + TIMEOUT_META_STRINGS);
    wrapper_req.context.emplace_back("ibmw-timeout");
    wrapper_req.context.emplace_back(std::to_string(client_call_wrapper_ptr->ctx_ref.Timeout().count()));
    for (size_t ii = 0; ii < meta_key_vals_array_len; ++ii) {
        wrapper_req.context.emplace_back(ibmw::util::ToStdStringView(meta_key_vals_array[ii]));
    }

    wrapper_req.data.resize(req_size);

    auto* cur_pos = wrapper_req.data.data();
    for (size_t ii = 0; ii < buffer_array_len; ++ii) {
        memcpy(cur_pos, buffer_array_data[ii].data, buffer_array_data[ii].len);
        cur_pos += buffer_array_data[ii].len;
    }

    auto timeout = client_call_wrapper_ptr->ctx_ref.Timeout();
    auto record_ptr = client_call_wrapper_ptr;

    int64_t sequence_number = 0;

    pthread_mutex_lock(&rpc_client_mutex_);
    rcl_ret_t ret = rcl_send_request(get_client_handle().get(), &wrapper_req, &sequence_number);

    MW_TRACE("Send ros2 req, func name '{}', seq num '{}'", client_call_wrapper_ptr->info.func_name, sequence_number);

    if (RCL_RET_OK != ret) [[unlikely]] {
        pthread_mutex_unlock(&rpc_client_mutex_);
        MW_WARN("Ros2 client send req failed, func name '{}', err info: {}", client_call_wrapper_ptr->info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
        return;
    }

    bool record_ret = client_tool_.Record(sequence_number, timeout, std::move(record_ptr));
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!record_ret) [[unlikely]] {
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*client_call_wrapper_ptr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }
}

} // namespace ibmw::extensions::ros2_extension
