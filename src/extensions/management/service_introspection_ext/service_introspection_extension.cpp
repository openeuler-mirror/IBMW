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

#include "service_introspection_ext/service_introspection_extension.h"

#include <charconv>
#include <cstdint>
#include <string_view>

#include "c/service/rpc_context_base.h"
#include "cpp/util/json_type_support.h"
#include "engine/engine.h"
#include "engine/service/service_driver_tools.h"
#include "service_introspection_ext/global.h"
#include "service_introspection_ext/service_introspection_types.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::service_introspection_extension::ServiceIntrospectionExtension::Options> {
    using Options = ibmw::extensions::service_introspection_extension::ServiceIntrospectionExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["client_info_topic_name"] = rhs.client_info_topic_name;
        node["server_info_topic_name"] = rhs.server_info_topic_name;

        if (rhs.mode == Options::Mode::kMeta) {
            node["mode"] = "meta";
        } else if (rhs.mode == Options::Mode::khybrid) {
            node["mode"] = "hybrid";
        } else if (rhs.mode == Options::Mode::kFull) {
            node["mode"] = "full";
        }

        if (rhs.rpc_serialization_type == Options::RpcSerializationType::kJson) {
            node["rpc_serialization_type"] = "json";
        } else if (rhs.rpc_serialization_type == Options::RpcSerializationType::kAuto) {
            node["rpc_serialization_type"] = "auto";
        }

        return node;
    }

    static Options::Mode DecodeMode(const std::string& mode)
    {
        if (mode == "meta") {
            return Options::Mode::kMeta;
        }
        if (mode == "hybrid") {
            return Options::Mode::khybrid;
        }
        if (mode == "full") {
            return Options::Mode::kFull;
        }
        throw ibmw::common::util::IbmwException("Invalid mode: " + mode);
    }

    static Options::RpcSerializationType DecodeRpcSerializationType(const std::string& rpcSerializationType)
    {
        if (rpcSerializationType == "json") {
            return Options::RpcSerializationType::kJson;
        }
        if (rpcSerializationType == "auto") {
            return Options::RpcSerializationType::kAuto;
        }
        throw ibmw::common::util::IbmwException("Invalid rpc serialization type: " + rpcSerializationType);
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["mode"]) {
            rhs.mode = DecodeMode(ibmw::common::util::StrToLower(node["mode"].as<std::string>()));
        }

        if (node["rpc_serialization_type"]) {
            rhs.rpc_serialization_type = DecodeRpcSerializationType(
                ibmw::common::util::StrToLower(node["rpc_serialization_type"].as<std::string>()));
        }

        rhs.client_info_topic_name = node["client_info_topic_name"].as<std::string>();
        rhs.server_info_topic_name = node["server_info_topic_name"].as<std::string>();

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::service_introspection_extension {

namespace {

// The ids come from peers (or are missing): never throw on bad input.
uint64_t ParseSequenceNumber(std::string_view value)
{
    uint64_t result = 0;
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
    return ec == std::errc() && end == value.data() + value.size() ? result : 0;
}

} // namespace

ServiceIntrospectionExtension::ServiceIntrospectionExtension()
{
    SetExtensionLogger(&g_logger);
}

bool ServiceIntrospectionExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
    }

    // Register filters
    RegisterClientFilter();
    RegisterServiceFilter();

    // Register publisher
    core_ptr_->RegisterHook(
        runtime::core::After(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kTransport),
        [this] { RegisterPublisher(); });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void ServiceIntrospectionExtension::OnShutdown()
{
    stop_flag_ = true;
}

void ServiceIntrospectionExtension::RegisterPublisher()
{
    using RpcMsgList = ibmw::protocols::service_introspection::RpcMsgList;

    auto setupPublisher = [this](const std::string& topicName) -> ibmw::transport::SenderRef {
        auto publisher = ibmw::transport::TransportRef(core_ptr_->GetTransportBus().GetBusAccess().NativeHandle())
                             .GetPublisher(topicName);

        MW_ASSERT(publisher, "Failed to get publisher for topic: {}", topicName);

        bool ret = publisher.RegisterSendType(ibmw::json::GetJsonMessageTypeSupport<RpcMsgList>());
        MW_ASSERT(ret, "Register publish type failed for topic: {}", topicName);

        return publisher;
    };

    // set client_info publisher
    publisher_ = setupPublisher(options_.client_info_topic_name);
    client_info_publisher_ = std::make_unique<ibmw::transport::SenderRef>(publisher_);

    // set server_info publisher
    if (options_.client_info_topic_name == options_.server_info_topic_name) {
        server_info_publisher_ = std::make_unique<ibmw::transport::SenderRef>(publisher_);
    } else {
        publisher2_ = setupPublisher(options_.server_info_topic_name);
        server_info_publisher_ = std::make_unique<ibmw::transport::SenderRef>(publisher2_);
    }
}

void ServiceIntrospectionExtension::RegisterClientFilter()
{
    using RpcMsgList = ibmw::protocols::service_introspection::RpcMsgList;
    using RpcMsg = ibmw::protocols::service_introspection::RpcMsg;

    static const std::string kMsgTypeName = "json:" + std::string(RpcMsgList::kTypeName);

    core_ptr_->GetServiceDispatcher().RegisterClientFilter(
        "service_introspection",
        [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
               ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
            wrapperPtr->callback = [this, wrapperPtr,
                                    callback{std::move(wrapperPtr->callback)}](ibmw::rpc::Status status) {
                // fill protocol
                RpcMsgList rpcMsgList;
                RpcMsg rpcMsg;

                // fill metadata
                rpcMsg.event_type = ibmw::protocols::service_introspection::ServiceEventType::kClient;
                rpcMsg.time_stamp = ibmw::common::util::GetCurTimestampNs();
                rpcMsg.service_name = wrapperPtr->info.func_name;
                rpcMsg.module_name = wrapperPtr->info.module_name;
                rpcMsg.driver_type = std::string(wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER));
                rpcMsg.sequence_number =
                    ParseSequenceNumber(wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_REQUEST_ID));
                rpcMsg.status_code = status.Code();

                std::string_view rpcSerializationType;
                if (options_.rpc_serialization_type == Options::RpcSerializationType::kJson) {
                    rpcSerializationType = "json";
                } else {
                    rpcSerializationType = wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);
                }

                if (options_.mode != Options::Mode::kMeta) { // fill request and response
                    auto reqStr = TrySerializeReqWithCache(*wrapperPtr, rpcSerializationType)->JoinToCharVector();
                    auto rspStr = TrySerializeRspWithCache(*wrapperPtr, rpcSerializationType)->JoinToCharVector();
                    rpcMsg.request = std::string(reqStr.data(), reqStr.size());
                    rpcMsg.response = std::string(rspStr.data(), rspStr.size());
                }

                rpcMsgList.rpc_msg.emplace_back(std::move(rpcMsg));

                // publish
                ibmw::transport::Context ctx;
                ctx.SetSerializationType("json");
                client_info_publisher_->Send(kMsgTypeName, ctx, static_cast<const void*>(&rpcMsgList));

                // call user's callback
                callback(status);
            };

            h(wrapperPtr);
        });
}

void ServiceIntrospectionExtension::RegisterServiceFilter()
{
    using RpcMsgList = ibmw::protocols::service_introspection::RpcMsgList;
    using RpcMsg = ibmw::protocols::service_introspection::RpcMsg;

    static const std::string kMsgTypeName = "json:" + std::string(RpcMsgList::kTypeName);

    core_ptr_->GetServiceDispatcher().RegisterServerFilter(
        "service_introspection",
        [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
               ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
            wrapperPtr->callback = [this, wrapperPtr,
                                    callback{std::move(wrapperPtr->callback)}](ibmw::rpc::Status status) {
                RpcMsgList rpcMsgList;
                RpcMsg rpcMsg;

                // fill metadata
                rpcMsg.event_type = ibmw::protocols::service_introspection::ServiceEventType::kServer;
                rpcMsg.time_stamp = ibmw::common::util::GetCurTimestampNs();
                rpcMsg.service_name = wrapperPtr->info.func_name;
                rpcMsg.module_name = wrapperPtr->info.module_name;
                rpcMsg.driver_type = std::string(wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER));
                rpcMsg.sequence_number =
                    ParseSequenceNumber(wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_RESPONSE_ID));
                rpcMsg.status_code = status.Code();

                std::string_view rpcSerializationType;
                if (options_.rpc_serialization_type == Options::RpcSerializationType::kJson) {
                    rpcSerializationType = "json";
                } else {
                    rpcSerializationType = wrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);
                }

                if (options_.mode == Options::Mode::kFull) { // fill request and response
                    auto reqStr = TrySerializeReqWithCache(*wrapperPtr, rpcSerializationType)->JoinToCharVector();
                    auto rspStr = TrySerializeRspWithCache(*wrapperPtr, rpcSerializationType)->JoinToCharVector();
                    rpcMsg.request = std::string(reqStr.data(), reqStr.size());
                    rpcMsg.response = std::string(rspStr.data(), rspStr.size());
                }

                rpcMsgList.rpc_msg.emplace_back(std::move(rpcMsg));

                // publish
                ibmw::transport::Context ctx;
                ctx.SetSerializationType("json");
                server_info_publisher_->Send(kMsgTypeName, ctx, static_cast<const void*>(&rpcMsgList));

                // call user's callback
                callback(status);
            };

            h(wrapperPtr);
        });
}

} // namespace ibmw::extensions::service_introspection_extension

IBMW_EXT_ENTRY(ibmw::extensions::service_introspection_extension::ServiceIntrospectionExtension)
