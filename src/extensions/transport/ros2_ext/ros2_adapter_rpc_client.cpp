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

#include <algorithm>
#include <utility>
#include "cpp/service/rpc_status.h"
#include "cpp/util/buffer.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver_tools.h"
#include "ros2_ext/global.h"

#include "ros2_ext_proto/srv/ros_rpc_wrapper.hpp"

namespace ibmw::extensions::ros2_extension {

Ros2AdapterClient::Ros2AdapterClient(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                                     rclcpp::node_interfaces::NodeGraphInterface::SharedPtr nodeGraph,
                                     const runtime::core::service::ClientFuncWrapper& clientFuncWrapper,
                                     const std::string& realRos2FuncName, const rclcpp::QoS& qos,
                                     ibmw::executor::ExecutorHandle timeoutExecutor)
    : rclcpp::ClientBase(nodeBase, std::move(nodeGraph)),
      client_func_wrapper_(clientFuncWrapper),
      real_ros2_func_name_(realRos2FuncName)
{
    rcl_client_options_t clientOptions = rcl_client_get_default_options();
    clientOptions.qos = qos.get_rmw_qos_profile();

    rcl_ret_t ret = rcl_client_init(
        this->get_client_handle().get(), this->get_rcl_node_handle(),
        static_cast<const rosidl_service_type_support_t*>(client_func_wrapper_.info.custom_type_support_ptr),
        real_ros2_func_name_.c_str(), &clientOptions);
    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rclNodeHandle = this->get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rclNodeHandle),
                                                 rcl_node_get_namespace(rclNodeHandle), true);
        }

        MW_WARN("Create ros2 client failed, func name '{}', err info: {}", client_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 client successfully, func name '{}'", client_func_wrapper_.info.func_name);
    }

    if (timeoutExecutor) {
        client_tool_.RegisterTimeoutExecutor(timeoutExecutor);
        client_tool_.RegisterTimeoutHandle([](auto&& clientCallWrapperPtr) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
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

void Ros2AdapterClient::handle_response(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> response)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 rsp, func name '{}', seq num '{}'", client_func_wrapper_.info.func_name,
             requestHeader->sequence_number);

    pthread_mutex_lock(&rpc_client_mutex_);
    auto msgRecorder = client_tool_.GetRecord(requestHeader->sequence_number);
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!msgRecorder) [[unlikely]] {
        // No record is found, which means that the call has timed out. The record has been deleted after the timeout
        // process is gone.
        MW_TRACE("Can not get req id {} from recorder.", requestHeader->sequence_number);
        return;
    }

    auto clientCallWrapperPtr = std::move(*msgRecorder);
    client_func_wrapper_.info.rsp_type_support_ref.Move(response.get(), clientCallWrapperPtr->rsp_ptr);
    CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
}

void Ros2AdapterClient::Call(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr)
{
    MW_TRACE("Invoke ros2 req, func name '{}'", clientCallWrapperPtr->info.func_name);

    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
    auto recordPtr = clientCallWrapperPtr;

    int64_t sequenceNumber = 0;

    pthread_mutex_lock(&rpc_client_mutex_);
    rcl_ret_t ret = rcl_send_request(get_client_handle().get(), clientCallWrapperPtr->req_ptr, &sequenceNumber);

    MW_TRACE("Send ros2 req, func name '{}', seq num '{}'", clientCallWrapperPtr->info.func_name, sequenceNumber);

    if (RCL_RET_OK != ret) [[unlikely]] {
        pthread_mutex_unlock(&rpc_client_mutex_);
        MW_WARN("Ros2 client send req failed, func name '{}', err info: {}", clientCallWrapperPtr->info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
        return;
    }

    bool recordRet = client_tool_.Record(sequenceNumber, timeout, std::move(recordPtr));
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!recordRet) [[unlikely]] {
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }
}

Ros2AdapterWrapperClient::Ros2AdapterWrapperClient(rclcpp::node_interfaces::NodeBaseInterface* nodeBase,
                                                   rclcpp::node_interfaces::NodeGraphInterface::SharedPtr nodeGraph,
                                                   const runtime::core::service::ClientFuncWrapper& clientFuncWrapper,
                                                   const std::string& realRos2FuncName, const rclcpp::QoS& qos,
                                                   ibmw::executor::ExecutorHandle timeoutExecutor)
    : rclcpp::ClientBase(nodeBase, std::move(nodeGraph)),
      client_func_wrapper_(clientFuncWrapper),
      real_ros2_func_name_(realRos2FuncName)
{
    rcl_client_options_t clientOptions = rcl_client_get_default_options();
    clientOptions.qos = qos.get_rmw_qos_profile();

    rcl_ret_t ret =
        rcl_client_init(this->get_client_handle().get(), this->get_rcl_node_handle(),
                        rosidl_typesupport_cpp::get_service_type_support_handle<ros2_ext_proto::srv::RosRpcWrapper>(),
                        real_ros2_func_name_.c_str(), &clientOptions);
    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rclNodeHandle = this->get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rclNodeHandle),
                                                 rcl_node_get_namespace(rclNodeHandle), true);
        }

        MW_WARN("Create ros2 client failed, func name '{}', err info: {}", client_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 client successfully, func name '{}'", client_func_wrapper_.info.func_name);
    }

    if (timeoutExecutor) {
        client_tool_.RegisterTimeoutExecutor(timeoutExecutor);
        client_tool_.RegisterTimeoutHandle([](auto&& clientCallWrapperPtr) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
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

void Ros2AdapterWrapperClient::handle_response(std::shared_ptr<rmw_request_id_t> requestHeader,
                                               std::shared_ptr<void> response)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 rsp, func name '{}', seq num '{}'", client_func_wrapper_.info.func_name,
             requestHeader->sequence_number);

    pthread_mutex_lock(&rpc_client_mutex_);
    auto msgRecorder = client_tool_.GetRecord(requestHeader->sequence_number);
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!msgRecorder) [[unlikely]] {
        // No record is found, which means that the call has timed out. The record has been deleted after the timeout
        // process is gone.
        MW_TRACE("Can not get req id {} from recorder.", requestHeader->sequence_number);
        return;
    }

    auto clientCallWrapperPtr = std::move(*msgRecorder);

    // Create and deserialize client rsp
    auto& wrapperRsp = *(static_cast<ros2_ext_proto::srv::RosRpcWrapper::Response*>(response.get()));

    if (wrapperRsp.code) {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(wrapperRsp.code));
        return;
    }

    ibmw_buffer_view_t bufferView{.data = wrapperRsp.data.data(), .len = wrapperRsp.data.size()};

    ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

    bool deserializeRet = client_func_wrapper_.info.rsp_type_support_ref.Deserialize(
        wrapperRsp.serialization_type, bufferArrayView, clientCallWrapperPtr->rsp_ptr);

    if (!deserializeRet) {
        // Calling callback
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
        return;
    }

    CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
}

void Ros2AdapterWrapperClient::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr)
{
    MW_TRACE("Invoke ros2 req, func name '{}'", clientCallWrapperPtr->info.func_name);

    // Check the legality of module name
    auto serializationType = clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);

    auto bufferArrayViewPtr =
        ibmw::runtime::core::service::TrySerializeReqWithCache(*clientCallWrapperPtr, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
        return;
    }

    // Fill wrapper_req
    const auto* bufferArrayData = bufferArrayViewPtr->Data();
    const size_t bufferArrayLen = bufferArrayViewPtr->Size();
    size_t reqSize = bufferArrayViewPtr->BufferSize();

    ros2_ext_proto::srv::RosRpcWrapper::Request wrapperReq;
    wrapperReq.serialization_type = serializationType;

    auto [metaKeyValsArray, metaKeyValsArrayLen] = clientCallWrapperPtr->ctx_ref.GetMetaKeyValsArray();
    // The timeout is sent first as one extra key, value pair.
    constexpr size_t timeoutMetaStrings = 2;
    wrapperReq.context.reserve(metaKeyValsArrayLen + timeoutMetaStrings);
    wrapperReq.context.emplace_back("ibmw-timeout");
    wrapperReq.context.emplace_back(std::to_string(clientCallWrapperPtr->ctx_ref.Timeout().count()));
    for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
        wrapperReq.context.emplace_back(ibmw::util::ToStdStringView(metaKeyValsArray[ii]));
    }

    wrapperReq.data.resize(reqSize);

    auto* curPos = wrapperReq.data.data();
    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        std::copy_n(static_cast<const uint8_t*>(bufferArrayData[ii].data), bufferArrayData[ii].len, curPos);
        curPos += bufferArrayData[ii].len;
    }

    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
    auto recordPtr = clientCallWrapperPtr;

    int64_t sequenceNumber = 0;

    pthread_mutex_lock(&rpc_client_mutex_);
    rcl_ret_t ret = rcl_send_request(get_client_handle().get(), &wrapperReq, &sequenceNumber);

    MW_TRACE("Send ros2 req, func name '{}', seq num '{}'", clientCallWrapperPtr->info.func_name, sequenceNumber);

    if (RCL_RET_OK != ret) [[unlikely]] {
        pthread_mutex_unlock(&rpc_client_mutex_);
        MW_WARN("Ros2 client send req failed, func name '{}', err info: {}", clientCallWrapperPtr->info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
        return;
    }

    bool recordRet = client_tool_.Record(sequenceNumber, timeout, std::move(recordPtr));
    pthread_mutex_unlock(&rpc_client_mutex_);

    if (!recordRet) [[unlikely]] {
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }
}

} // namespace ibmw::extensions::ros2_extension
