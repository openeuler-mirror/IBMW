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

#include "ros2_ext/ros2_adapter_rpc_server.h"
#include "cpp/service/rpc_status.h"
#include "cpp/util/buffer.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver_tools.h"
#include "ros2_ext/global.h"

#include <algorithm>

#include "ros2_ext_proto/srv/ros_rpc_wrapper.hpp"

namespace ibmw::extensions::ros2_extension {

namespace {
// Context is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;

// Reads the context of a wrapper request; a leading "ibmw-timeout" entry is the call timeout.
void ReadWrapperContext(const ros2_ext_proto::srv::RosRpcWrapper::Request& wrapperReq, ibmw::rpc::Context& ctx)
{
    for (size_t ii = 0; ii + 1 < wrapperReq.context.size(); ii += META_STRINGS_PER_ENTRY) {
        const auto& key = wrapperReq.context[ii];
        const auto& val = wrapperReq.context[ii + 1];
        if (ii == 0 && key == "ibmw-timeout") {
            ctx.SetTimeout(std::chrono::nanoseconds(std::stoll(val)));
            continue;
        }
        ctx.SetMetaValue(key, val);
    }
}
} // namespace

Ros2AdapterServer::Ros2AdapterServer(const std::shared_ptr<rcl_node_t>& nodeHandle,
                                     const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                                     const std::string& realRos2FuncName, const rclcpp::QoS& qos)
    : rclcpp::ServiceBase(nodeHandle), service_func_wrapper_(serviceFuncWrapper), real_ros2_func_name_(realRos2FuncName)
{
    // rcl does the static memory allocation here
    service_handle_ = std::shared_ptr<rcl_service_t>(new rcl_service_t, [nodeHandle](rcl_service_t* service) {
        if (rcl_service_fini(service, nodeHandle.get()) != RCL_RET_OK) {
            RCLCPP_ERROR(rclcpp::get_node_logger(nodeHandle.get()).get_child("rclcpp"),
                         "Error in destruction of rcl service handle: %s", rcl_get_error_string().str);
            rcl_reset_error();
        }
        delete service;
    });
    *service_handle_.get() = rcl_get_zero_initialized_service();

    rcl_service_options_t serviceOptions = rcl_service_get_default_options();
    serviceOptions.qos = qos.get_rmw_qos_profile();
    rcl_ret_t ret = rcl_service_init(
        service_handle_.get(), nodeHandle.get(),
        static_cast<const rosidl_service_type_support_t*>(serviceFuncWrapper.info.custom_type_support_ptr),
        real_ros2_func_name_.c_str(), &serviceOptions);

    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rclNodeHandle = get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rclNodeHandle),
                                                 rcl_node_get_namespace(rclNodeHandle), true);
        }

        MW_WARN("Create ros2 service failed, func name '{}', err info: {}", service_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 service successfully, func name '{}'", service_func_wrapper_.info.func_name);
    }
}

std::shared_ptr<void> Ros2AdapterServer::create_request()
{
    MW_TRACE("Create ros2 req, func name '{}'", service_func_wrapper_.info.func_name);
    return service_func_wrapper_.info.req_type_support_ref.CreateSharedPtr();
}

std::shared_ptr<rmw_request_id_t> Ros2AdapterServer::create_request_header()
{
    MW_TRACE("Create ros2 req header, func name '{}'", service_func_wrapper_.info.func_name);
    return std::make_shared<rmw_request_id_t>();
}

void Ros2AdapterServer::handle_request(std::shared_ptr<rmw_request_id_t> requestHeader, std::shared_ptr<void> request)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 req, func name '{}', seq num '{}'", service_func_wrapper_.info.func_name,
             requestHeader->sequence_number);

    // Create a service invoke wrapper
    auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
        runtime::core::service::ServiceMessageFrame{.info = service_func_wrapper_.info});

    // Create service ctx
    auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
    serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

    ctxPtr->SetFunctionName(service_func_wrapper_.info.func_name);
    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, "ros2");

    // service req
    serviceInvokeWrapperPtr->req_ptr = request.get();

    // Create service rsp
    std::shared_ptr<void> serviceRspPtr = service_func_wrapper_.info.rsp_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

    // Set callback
    serviceInvokeWrapperPtr->callback = [this, serviceRspPtr, ctxPtr, request,
                                         requestHeader](ibmw::rpc::Status status) {
        MW_TRACE("Handle ros2 req completed, func name '{}', seq num '{}'", service_func_wrapper_.info.func_name,
                 requestHeader->sequence_number);

        // Send rsp
        rcl_ret_t ret = rcl_send_response(service_handle_.get(), requestHeader.get(), serviceRspPtr.get());

        if (ret != RCL_RET_OK) {
            MW_WARN("Send ros2 rsp failed, func name '{}', err info: {}", service_func_wrapper_.info.func_name,
                    rcl_get_error_string().str);
            rcl_reset_error();
        }
    };

    service_func_wrapper_.service_func(serviceInvokeWrapperPtr);
}

Ros2AdapterWrapperServer::Ros2AdapterWrapperServer(const std::shared_ptr<rcl_node_t>& nodeHandle,
                                                   const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                                                   const std::string& realRos2FuncName, const rclcpp::QoS& qos)
    : rclcpp::ServiceBase(nodeHandle), service_func_wrapper_(serviceFuncWrapper), real_ros2_func_name_(realRos2FuncName)
{
    // rcl does the static memory allocation here
    service_handle_ = std::shared_ptr<rcl_service_t>(new rcl_service_t, [nodeHandle](rcl_service_t* service) {
        if (rcl_service_fini(service, nodeHandle.get()) != RCL_RET_OK) {
            RCLCPP_ERROR(rclcpp::get_node_logger(nodeHandle.get()).get_child("rclcpp"),
                         "Error in destruction of rcl service handle: %s", rcl_get_error_string().str);
            rcl_reset_error();
        }
        delete service;
    });
    *service_handle_.get() = rcl_get_zero_initialized_service();

    rcl_service_options_t serviceOptions = rcl_service_get_default_options();
    serviceOptions.qos = qos.get_rmw_qos_profile();
    rcl_ret_t ret =
        rcl_service_init(service_handle_.get(), nodeHandle.get(),
                         rosidl_typesupport_cpp::get_service_type_support_handle<ros2_ext_proto::srv::RosRpcWrapper>(),
                         real_ros2_func_name_.c_str(), &serviceOptions);

    if (ret != RCL_RET_OK) {
        if (ret == RCL_RET_SERVICE_NAME_INVALID) {
            auto* rclNodeHandle = get_rcl_node_handle();
            // this will throw on any validation problem
            rcl_reset_error();
            rclcpp::expand_topic_or_service_name(real_ros2_func_name_, rcl_node_get_name(rclNodeHandle),
                                                 rcl_node_get_namespace(rclNodeHandle), true);
        }

        MW_WARN("Create ros2 service failed, func name '{}', err info: {}", service_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    } else {
        MW_TRACE("Create ros2 service successfully, func name '{}'", service_func_wrapper_.info.func_name);
    }
}

std::shared_ptr<void> Ros2AdapterWrapperServer::create_request()
{
    MW_TRACE("Create ros2 req, func name '{}'", service_func_wrapper_.info.func_name);
    return std::make_shared<ros2_ext_proto::srv::RosRpcWrapper::Request>();
}

std::shared_ptr<rmw_request_id_t> Ros2AdapterWrapperServer::create_request_header()
{
    MW_TRACE("Create ros2 req header, func name '{}'", service_func_wrapper_.info.func_name);
    return std::make_shared<rmw_request_id_t>();
}

void Ros2AdapterWrapperServer::handle_request(std::shared_ptr<rmw_request_id_t> requestHeader,
                                              std::shared_ptr<void> request)
{
    if (!run_flag_.load()) {
        return;
    }

    MW_TRACE("Handle ros2 req, func name '{}', seq num '{}'", service_func_wrapper_.info.func_name,
             requestHeader->sequence_number);

    // Create a service invoke wrapper
    auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
        runtime::core::service::ServiceMessageFrame{.info = service_func_wrapper_.info});
    const auto& info = serviceInvokeWrapperPtr->info;

    // Create ctx
    auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
    serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

    // Get fields
    auto& wrapperReq = *(static_cast<ros2_ext_proto::srv::RosRpcWrapper::Request*>(request.get()));

    ReadWrapperContext(wrapperReq, *ctxPtr);

    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE, wrapperReq.serialization_type);

    ctxPtr->SetFunctionName(service_func_wrapper_.info.func_name);
    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, "ros2");

    // service req deserialization
    ibmw_buffer_view_t bufferView{.data = wrapperReq.data.data(), .len = wrapperReq.data.size()};

    ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

    std::shared_ptr<void> serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

    bool deserializeRet =
        info.req_type_support_ref.Deserialize(wrapperReq.serialization_type, bufferArrayView, serviceReqPtr.get());

    if (!deserializeRet) [[unlikely]] {
        MW_ERROR("ROS2 wrapper req deserialize failed.");

        ReturnRspWithStatusCode(requestHeader, IBMW_RPC_STATUS_SVR_DESERIALIZATION_FAILED);

        return;
    }

    // Create service rsp
    std::shared_ptr<void> serviceRspPtr = info.rsp_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

    // Set callback
    serviceInvokeWrapperPtr->callback = [this, serviceInvokeWrapperPtr, ctxPtr, serviceReqPtr, serviceRspPtr,
                                         serializationType{std::move(wrapperReq.serialization_type)},
                                         requestHeader](ibmw::rpc::Status status) {
        SendWrapperResult(status, *serviceInvokeWrapperPtr, serializationType, requestHeader);
    };

    // Call service rpc
    service_func_wrapper_.service_func(serviceInvokeWrapperPtr);
}

void Ros2AdapterWrapperServer::SendWrapperResult(ibmw::rpc::Status status,
                                                 runtime::core::service::ServiceMessageFrame& serviceFrame,
                                                 const std::string& serializationType,
                                                 const std::shared_ptr<rmw_request_id_t>& requestHeader)
{
    MW_TRACE("Handle ros2 req completed, func name '{}', seq num '{}'", service_func_wrapper_.info.func_name,
             requestHeader->sequence_number);

    if (!status.OK()) [[unlikely]] {
        // If the code is not suc, then deserialization is not necessary
        ReturnRspWithStatusCode(requestHeader, status.Code());
        return;
    }

    // service rsp serialization
    auto bufferArrayViewPtr = ibmw::runtime::core::service::TrySerializeRspWithCache(serviceFrame, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        ReturnRspWithStatusCode(requestHeader, IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED);
        return;
    }

    const auto* bufferArrayData = bufferArrayViewPtr->Data();
    const size_t bufferArrayLen = bufferArrayViewPtr->Size();
    size_t rspSize = bufferArrayViewPtr->BufferSize();

    auto wrapperRspPtr = std::make_shared<ros2_ext_proto::srv::RosRpcWrapper::Response>();
    wrapperRspPtr->code = 0;
    wrapperRspPtr->serialization_type = serializationType;
    wrapperRspPtr->data.resize(rspSize);

    auto* curPos = wrapperRspPtr->data.data();
    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        std::copy_n(static_cast<const uint8_t*>(bufferArrayData[ii].data), bufferArrayData[ii].len, curPos);
        curPos += bufferArrayData[ii].len;
    }

    // Send rsp
    rcl_ret_t ret = rcl_send_response(service_handle_.get(), requestHeader.get(), wrapperRspPtr.get());

    if (ret != RCL_RET_OK) {
        MW_WARN("Send ros2 rsp failed, func name '{}', err info: {}", service_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    }
}

void Ros2AdapterWrapperServer::ReturnRspWithStatusCode(const std::shared_ptr<rmw_request_id_t>& requestHeader,
                                                       uint32_t code)
{
    auto wrapperRspPtr = std::make_shared<ros2_ext_proto::srv::RosRpcWrapper::Response>();
    wrapperRspPtr->code = code;

    // Send rsp
    rcl_ret_t ret = rcl_send_response(service_handle_.get(), requestHeader.get(), wrapperRspPtr.get());

    if (ret != RCL_RET_OK) {
        MW_WARN("Send ros2 rsp failed, func name '{}', err info: {}", service_func_wrapper_.info.func_name,
                rcl_get_error_string().str);
        rcl_reset_error();
    }
}

} // namespace ibmw::extensions::ros2_extension
