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

#include "mqtt_ext/mqtt_rpc_driver.h"

#include <array>
#include <optional>
#include <regex>

#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver_tools.h"
#include "mqtt_ext/global.h"
#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "base/url_parser.h"

namespace {
// Highest MQTT QoS level (2 = exactly once).
constexpr int MAX_MQTT_QOS = 2;
// Largest value a uint8 length/count field in the packet header can hold.
constexpr size_t MAX_UINT8_FIELD_VALUE = 255;
// Context meta is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;
// Byte size of the uint16 length prefix written before each meta string.
constexpr size_t UINT16_LEN_PREFIX_SIZE = 2;
// Byte size of the uint32 request id and of the uint32 status code in a packet.
constexpr size_t REQ_ID_SIZE = 4;
constexpr size_t STATUS_CODE_SIZE = 4;
constexpr size_t BYTES_PER_KIB = 1024;
} // namespace

namespace YAML {
template <>
struct convert<ibmw::extensions::mqtt_extension::MqttRpcDriver::Options> {
    using Options = ibmw::extensions::mqtt_extension::MqttRpcDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["timeout_executor"] = rhs.timeout_executor;

        node["clients"] = YAML::Node();
        for (const auto& clientOptions : rhs.clients_options) {
            Node clientOptionsNode;
            clientOptionsNode["func_name"] = clientOptions.func_name;
            clientOptionsNode["server_mqtt_id"] = clientOptions.server_mqtt_id;
            clientOptionsNode["qos"] = clientOptions.qos;
            node["clients"].push_back(clientOptionsNode);
        }

        node["servers"] = YAML::Node();
        for (const auto& serverOptions : rhs.servers_options) {
            Node serverOptionsNode;
            serverOptionsNode["func_name"] = serverOptions.func_name;
            serverOptionsNode["allow_share"] = serverOptions.allow_share;
            serverOptionsNode["qos"] = serverOptions.qos;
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

                if (clientOptionsNode["server_mqtt_id"]) {
                    clientOptions.server_mqtt_id = clientOptionsNode["server_mqtt_id"].as<std::string>();
                }

                int qos = 2;
                if (clientOptionsNode["qos"]) {
                    qos = clientOptionsNode["qos"].as<int>();
                }
                MW_ASSERT(qos >= 0 && qos <= MAX_MQTT_QOS, "Invalid Mqtt qos: {}", qos);
                clientOptions.qos = qos;

                rhs.clients_options.emplace_back(std::move(clientOptions));
            }
        }

        if (node["servers"] && node["servers"].IsSequence()) {
            for (const auto& serverOptionsNode : node["servers"]) {
                auto serverOptions =
                    Options::ServerOptions{.func_name = serverOptionsNode["func_name"].as<std::string>()};

                if (serverOptionsNode["allow_share"]) {
                    serverOptions.allow_share = serverOptionsNode["allow_share"].as<bool>();
                }

                int qos = 2;
                if (serverOptionsNode["qos"]) {
                    qos = serverOptionsNode["qos"].as<int>();
                }
                MW_ASSERT(qos >= 0 && qos <= MAX_MQTT_QOS, "Invalid Mqtt qos: {}", qos);

                serverOptions.qos = qos;

                rhs.servers_options.emplace_back(std::move(serverOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::mqtt_extension {

namespace {
constexpr std::string_view kRspTopicPrefix = "ibmw_rpc_rsp/";

// Sends the service directory to the reply topic named in a directory request.
void AnswerDirectoryRequest(const ibmw::discovery::service_protocol::Catalog& catalog, MQTTAsync client,
                            const MQTTAsync_message* message)
{
    namespace directory = ibmw::discovery::service_protocol;
    try {
        constexpr std::string_view prefix = directory::kMqttReplyPrefix;
        if (message->retained || message->payloadlen != static_cast<int>(prefix.size() + 20)) {
            return;
        }
        const std::string topic(static_cast<const char*>(message->payload), message->payloadlen);
        if (!topic.starts_with(prefix) ||
            topic.find_first_not_of("0123456789abcdef", prefix.size()) != std::string::npos) {
            return;
        }
        const auto payload = catalog.Encode();
        MQTTAsync_message reply = MQTTAsync_message_initializer;
        reply.payload = const_cast<char*>(payload.data());
        reply.payloadlen = static_cast<int>(payload.size());
        reply.qos = 1;
        const auto code = MQTTAsync_sendMessage(client, topic.c_str(), &reply, nullptr);
        // Requests come from any broker client; rate-limit so a flood cannot flood the log.
        if (code != MQTTASYNC_SUCCESS) {
            MW_WARN_INTERVAL(1000, "Cannot send MQTT service directory: {}", code);
        }
    } catch (const std::exception& error) {
        MW_WARN_INTERVAL(1000, "Cannot produce MQTT service directory: {}", error.what());
    } catch (...) {
        MW_WARN_INTERVAL(1000, "Cannot produce MQTT service directory: unknown exception");
    }
}

// True when the configured function name pattern matches the function name,
// with or without its prefix. A bad pattern is logged and does not match.
template <typename OptionT>
bool FuncNameMatches(const std::string& funcName, const OptionT& option)
{
    try {
        auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
        return std::regex_match(funcName.begin(), funcName.end(),
                                std::regex(option.func_name, std::regex::ECMAScript)) ||
               std::regex_match(realFuncName.begin(), realFuncName.end(),
                                std::regex(option.func_name, std::regex::ECMAScript));
    } catch (const std::exception& e) {
        MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", option.func_name, funcName, e.what());
        return false;
    }
}
// Byte size of the context meta block: count byte plus length-prefixed strings.
size_t ContextMetaSize(const ibmw_string_view_array_t& metaKeyVals)
{
    size_t contextMetaKvSize = 1;
    for (size_t ii = 0; ii < metaKeyVals.len; ++ii) {
        contextMetaKvSize += (UINT16_LEN_PREFIX_SIZE + metaKeyVals.str_array[ii].len);
    }
    return contextMetaKvSize;
}

struct RequestHeader {
    std::string_view serialization_type;
    const std::string& rsp_topic;
    uint32_t req_id;
};

// Writes a request packet: header, context meta and the serialized request.
template <typename BufferArrayT>
void WriteRequestPacket(ibmw::common::util::BufferOperator& bufOper, const RequestHeader& header,
                        const ibmw_string_view_array_t& metaKeyVals, const BufferArrayT& bufferArray)
{
    namespace util = ibmw::common::util;

    bufOper.SetString(header.serialization_type, util::BufferLenType::kUInt8);
    bufOper.SetString(header.rsp_topic, util::BufferLenType::kUInt8);
    bufOper.SetUint32(header.req_id);

    bufOper.SetUint8(static_cast<uint8_t>(metaKeyVals.len / META_STRINGS_PER_ENTRY));
    for (size_t ii = 0; ii < metaKeyVals.len; ++ii) {
        bufOper.SetString(ibmw::util::ToStdStringView(metaKeyVals.str_array[ii]), util::BufferLenType::kUInt16);
    }

    // data
    const auto* bufferArrayData = bufferArray.Data();
    const size_t bufferArrayLen = bufferArray.Size();
    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
    }
}
} // namespace

void MqttRpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Mqtt Service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    client_tool_ptr_ = std::make_unique<
        runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>>>();

    if (!options_.timeout_executor.empty()) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

        auto timeoutExecutor = get_executor_func_(options_.timeout_executor);

        MW_REQUIRE(timeoutExecutor, "Get timeout executor '{}' failed.", options_.timeout_executor);

        client_tool_ptr_->RegisterTimeoutExecutor(timeoutExecutor);
        client_tool_ptr_->RegisterTimeoutHandle([](auto&& clientCallWrapperPtr) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });

        MW_TRACE("Mqtt service driver enable the timeout function, use '{}' as timeout executor.",
                 options_.timeout_executor);
    } else {
        MW_TRACE("Mqtt service driver does not enable the timeout function.");
    }

    // Use a non-shared subscription: every runtime answers on the querying
    // client's unique reply topic. Nothing is retained at the broker.
    namespace directory = ibmw::discovery::service_protocol;
    sub_info_vec_.push_back({directory::kMqttRequestTopic, 1});
    msg_handle_catalog_ptr_->RegisterMsgHandle(
        directory::kMqttRequestTopic, [catalog = discovery_catalog_, client = client_](MQTTAsync_message* message) {
            AnswerDirectoryRequest(*catalog, client, message);
        });

    optionsNode = options_;
}

void MqttRpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
    // The extension already waited (bounded) for the first connect attempt.
}
void MqttRpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    UnSubscribeMqttTopic();

    // Wait for in-flight response handlers before releasing the client tool
    // they use (TRANS-015). The catalog is shared with the transport driver:
    // whichever shuts down first stops intake for both, so answers arriving
    // after that end their calls by timeout.
    msg_handle_catalog_ptr_->Shutdown();

    // client_tool_ptr_ stays until destruction: Call() and late handlers may
    // still reach it after Shutdown. Calls still waiting then get their result
    // from the destructor.
}

MqttRpcDriver::~MqttRpcDriver()
{
    if (!client_tool_ptr_) {
        return;
    }
    client_tool_ptr_->AbandonAll([](auto&& clientCallWrapperPtr) {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
    });
}

void MqttRpcDriver::SendServiceResponse(runtime::core::service::ServiceMessageFrame& serviceInvokeWrapper, int qos,
                                        const std::string& serializationType, const std::string& mqttPubTopic,
                                        const char* reqIdBuf, ibmw::rpc::Status status)
{
    namespace util = ibmw::common::util;

    if (!status.OK()) [[unlikely]] {
        // If the code is not suc, then deserialization is not necessary
        ReturnRspWithStatusCode(mqttPubTopic, qos, serializationType, reqIdBuf, status.Code());

        return;
    }

    // service rsp serialization
    auto bufferArrayViewPtr =
        ibmw::runtime::core::service::TrySerializeRspWithCache(serviceInvokeWrapper, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        ReturnRspWithStatusCode(mqttPubTopic, qos, serializationType, reqIdBuf,
                                IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED);

        return;
    }

    const auto* bufferArrayData = bufferArrayViewPtr->Data();
    const size_t bufferArrayLen = bufferArrayViewPtr->Size();
    size_t rspSize = bufferArrayViewPtr->BufferSize();

    size_t mqttPkgSize = 1 + serializationType.size() + REQ_ID_SIZE + STATUS_CODE_SIZE + rspSize;

    if (mqttPkgSize > max_pkg_size_) [[unlikely]] {
        MW_WARN("Mqtt publish failed, pkg is too large, limit {}k, actual {}k", max_pkg_size_ / BYTES_PER_KIB,
                mqttPkgSize / BYTES_PER_KIB);

        ReturnRspWithStatusCode(mqttPubTopic, qos, serializationType, reqIdBuf, IBMW_RPC_STATUS_SVR_UNKNOWN);
        return;
    }

    std::vector<char> msgBufVec(mqttPkgSize);
    util::BufferOperator bufOper(msgBufVec.data(), msgBufVec.size());

    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);
    bufOper.SetBuffer(reqIdBuf, REQ_ID_SIZE);
    bufOper.SetUint32(0);

    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
    }

    MQTTAsync_message pubmsg = MQTTAsync_message_initializer;
    pubmsg.payload = msgBufVec.data();
    pubmsg.payloadlen = static_cast<int>(msgBufVec.size()); // <= max_pkg_size_ <= INT_MAX
    pubmsg.qos = qos;
    pubmsg.retained = 0;

    MW_TRACE("Mqtt publish to '{}'", mqttPubTopic);
    int rc = MQTTAsync_sendMessage(client_, mqttPubTopic.data(), &pubmsg, NULL);
    MW_CHECK_WARN(rc == MQTTASYNC_SUCCESS, "publish mqtt msg failed, topic: {}, code: {}", mqttPubTopic, rc);
}

void MqttRpcDriver::HandleServiceRequest(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper, int qos,
                                         const MQTTAsync_message* message)
{
    namespace util = ibmw::common::util;

    // Create a service invoke wrapper
    auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
        runtime::core::service::ServiceMessageFrame{.info = serviceFuncWrapper.info});
    const auto& info = serviceInvokeWrapperPtr->info;

    // Create service ctx
    auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
    serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

    // Get fields
    util::ConstBufferOperator bufOper(static_cast<const char*>(message->payload), message->payloadlen);

    std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE, serializationType);

    std::string mqttPubTopic(bufOper.GetString(util::BufferLenType::kUInt8));
    // Answers only go to client answer topics, never to a topic of the
    // peer's choice (e.g. a data or request topic).
    if (!mqttPubTopic.starts_with(kRspTopicPrefix)) [[unlikely]] {
        MW_WARN_INTERVAL(5000, "Drop rpc request for '{}': answer topic must start with '{}'.", info.func_name,
                         kRspTopicPrefix);
        return;
    }

    std::array<char, REQ_ID_SIZE> reqIdBuf{};
    bufOper.GetBuffer(reqIdBuf.data(), REQ_ID_SIZE);

    // Get context
    size_t ctxNum = bufOper.GetUint8();
    for (size_t ii = 0; ii < ctxNum; ++ii) {
        auto key = bufOper.GetString(util::BufferLenType::kUInt16);
        auto val = bufOper.GetString(util::BufferLenType::kUInt16);
        ctxPtr->SetMetaValue(key, val);
    }

    ctxPtr->SetFunctionName(info.func_name);
    ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, Name());

    // service req deserialization
    auto remainingBuf = bufOper.GetRemainingBuffer();
    ibmw_buffer_view_t bufferView{.data = remainingBuf.data(), .len = remainingBuf.size()};

    ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

    std::shared_ptr<void> serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

    bool deserializeRet =
        info.req_type_support_ref.Deserialize(serializationType, bufferArrayView, serviceReqPtr.get());

    if (!deserializeRet) [[unlikely]] {
        MW_ERROR("Mqtt req deserialize failed.");

        ReturnRspWithStatusCode(mqttPubTopic, qos, serializationType, reqIdBuf.data(),
                                IBMW_RPC_STATUS_SVR_DESERIALIZATION_FAILED);

        return;
    }

    // Create service rsp
    std::shared_ptr<void> serviceRspPtr = info.rsp_type_support_ref.CreateSharedPtr();
    serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

    // Set callback
    serviceInvokeWrapperPtr->callback = [this, serviceInvokeWrapperPtr, qos, ctxPtr, serviceReqPtr, serviceRspPtr,
                                         serializationType{std::move(serializationType)},
                                         mqttPubTopic{std::move(mqttPubTopic)}, reqIdBuf](ibmw::rpc::Status status) {
        SendServiceResponse(*serviceInvokeWrapperPtr, qos, serializationType, mqttPubTopic, reqIdBuf.data(), status);
    };

    // Call service rpc
    serviceFuncWrapper.service_func(serviceInvokeWrapperPtr);
}

bool MqttRpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }
        // Before any side effect: no subscription without a catalog handle.
        if (msg_handle_catalog_ptr_->IsSealed()) {
            MW_ERROR("Service func can only be registered before the engine starts.");
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = serviceFuncWrapper.info;

        bool allowShare = true;
        int qos = 2;

        auto findOptionItr = std::find_if(options_.servers_options.begin(), options_.servers_options.end(),
                                          [&info](const Options::ServerOptions& serverOption) {
                                              return FuncNameMatches(info.func_name, serverOption);
                                          });

        if (findOptionItr != options_.servers_options.end()) {
            allowShare = findOptionItr->allow_share;
            qos = findOptionItr->qos;
        }

        auto handle = [this, qos, &serviceFuncWrapper](MQTTAsync_message* message) {
            try {
                HandleServiceRequest(serviceFuncWrapper, qos, message);
            } catch (const std::exception& e) {
                MW_WARN("Handle mqtt rpc msg failed, exception info: {}", e.what());
            }
        };

        // check allow_share
        if (allowShare) {
            std::string mqttSubTopic = "ibmw_rpc_req/" + util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name));
            std::string shareMqttSubTopic = "$share/ibmw/" + mqttSubTopic;
            sub_info_vec_.emplace_back(MqttSubInfo{shareMqttSubTopic, qos});

            msg_handle_catalog_ptr_->RegisterMsgHandle(mqttSubTopic, handle);
        }

        std::string mqttSubTopic2 = "ibmw_rpc_req/" + util::UrlEncode(client_id_) + "/" +
                                    util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name));
        sub_info_vec_.emplace_back(MqttSubInfo{mqttSubTopic2, qos});

        msg_handle_catalog_ptr_->RegisterMsgHandle(mqttSubTopic2, handle);
        discovery_catalog_->Add(info.func_name, info.req_type_support_ref.TypeName(),
                                info.rsp_type_support_ref.TypeName());

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void MqttRpcDriver::HandleClientResponse(const std::string& func, const MQTTAsync_message* message)
{
    namespace util = ibmw::common::util;

    std::shared_ptr<runtime::core::service::ServiceMessageFrame> clientCallWrapperPtr;

    try {
        util::ConstBufferOperator bufOper(static_cast<const char*>(message->payload), message->payloadlen);

        std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
        uint32_t reqId = bufOper.GetUint32();
        uint32_t code = bufOper.GetUint32();

        // Only an answer on the topic of the called function completes
        // the call (the topic is part of what the client asked for).
        auto msgRecorder = client_tool_ptr_->GetRecordIf(reqId, [&func](const auto& record) {
            return rpc::GetFuncNameWithoutPrefix(record->info.func_name) == func;
        });
        if (!msgRecorder) [[unlikely]] {
            // No record is found, which means that the call has timed out. The record has been deleted
            // after the timeout process is gone.
            MW_TRACE("Can not get req id {} from recorder.", reqId);
            return;
        }

        // Get the record
        clientCallWrapperPtr = std::move(*msgRecorder);

        if (code) [[unlikely]] {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(code));
            return;
        }

        const auto& info = clientCallWrapperPtr->info;

        // client rsp deserialization
        auto remainingBuf = bufOper.GetRemainingBuffer();
        ibmw_buffer_view_t bufferView{.data = remainingBuf.data(), .len = remainingBuf.size()};

        ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

        bool deserializeRet =
            info.rsp_type_support_ref.Deserialize(serializationType, bufferArrayView, clientCallWrapperPtr->rsp_ptr);

        if (!deserializeRet) {
            // Deserialization failed
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
            return;
        }

        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
        return;
    } catch (const std::exception& e) {
        MW_WARN("Handle mqtt rpc msg failed, exception info: {}", e.what());
    }

    if (clientCallWrapperPtr) {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
    }
}

bool MqttRpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }
        // Before any side effect: no subscription without a catalog handle.
        if (msg_handle_catalog_ptr_->IsSealed()) {
            MW_ERROR("Client func can only be registered before the engine starts.");
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = clientFuncWrapper.info;

        std::string serverMqttId;
        int qos = 2;

        auto findOptionItr = std::find_if(options_.clients_options.begin(), options_.clients_options.end(),
                                          [&info](const Options::ClientOptions& clientOption) {
                                              return FuncNameMatches(info.func_name, clientOption);
                                          });

        if (findOptionItr != options_.clients_options.end()) {
            serverMqttId = findOptionItr->server_mqtt_id;
            qos = findOptionItr->qos;
        }

        client_cfg_info_map_.emplace(rpc::GetFuncNameWithoutPrefix(info.func_name),
                                     ClientCfgInfo{.server_mqtt_id = serverMqttId, .qos = qos});

        std::string mqttSubTopic = "ibmw_rpc_rsp/" + util::UrlEncode(client_id_) + "/" +
                                   util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name));

        if (mqttSubTopic.size() > MAX_UINT8_FIELD_VALUE) {
            MW_ERROR("Too long mqtt topic name: {}", mqttSubTopic);
            return false;
        }

        sub_info_vec_.emplace_back(MqttSubInfo{mqttSubTopic, qos});

        msg_handle_catalog_ptr_->RegisterMsgHandle(
            mqttSubTopic, [this, func = std::string(rpc::GetFuncNameWithoutPrefix(info.func_name))](
                              MQTTAsync_message* message) { HandleClientResponse(func, message); });

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool MqttRpcDriver::IsClientReady(std::string_view, std::string_view function) const noexcept
{
    try {
        const auto name = rpc::GetFuncNameWithoutPrefix(function);
        if (state_.load() != State::kStart || !MQTTAsync_isConnected(client_) || !client_cfg_info_map_.contains(name)) {
            return false;
        }
        const auto subscriptions = std::atomic_load(&subscriptions_);
        if (!subscriptions) {
            return false;
        }
        const auto topic = "ibmw_rpc_rsp/" + common::util::UrlEncode(client_id_) + "/" + common::util::UrlEncode(name);
        const auto subscription = subscriptions->find(topic);
        // Completion publishes the failure flag; read it after pending reaches zero.
        return subscription != subscriptions->end() && subscription->second->pending.load() == 0 &&
               !subscription->second->failed.load();
    } catch (...) {
        return false;
    }
}

bool MqttRpcDriver::ResolveCallTarget(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                                      std::string_view realFuncName, std::string& serverMqttId, int& qos)
{
    namespace util = ibmw::common::util;

    auto findItr = client_cfg_info_map_.find(realFuncName);
    if (findItr != client_cfg_info_map_.end()) {
        serverMqttId = findItr->second.server_mqtt_id;
        qos = findItr->second.qos;
    }

    // url: mqtt://server_mqtt_id
    auto toAddr = clientCallWrapper.ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_TO_ADDR);
    if (toAddr.empty()) {
        return true;
    }
    auto url = util::ParseUrl<std::string_view>(toAddr);
    if (!url) {
        return true;
    }
    if (url->protocol != Name()) [[unlikely]] {
        MW_WARN("Invalid addr: {}", toAddr);
        CallResultCallback(clientCallWrapper, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return false;
    }
    serverMqttId = url->host;
    return true;
}

int MqttRpcDriver::PublishRequest(std::vector<char>& msgBufVec, int qos, const std::string& serverMqttId,
                                  std::string_view realFuncName)
{
    namespace util = ibmw::common::util;

    MQTTAsync_message pubmsg = MQTTAsync_message_initializer;
    pubmsg.payload = msgBufVec.data();
    pubmsg.payloadlen = static_cast<int>(msgBufVec.size()); // <= max_pkg_size_ <= INT_MAX
    pubmsg.qos = qos;
    pubmsg.retained = 0;

    // topic: ibmw_rpc_req/uri
    std::string mqttPubTopic;
    if (serverMqttId.empty()) {
        mqttPubTopic = "ibmw_rpc_req/" + util::UrlEncode(realFuncName);
    } else {
        mqttPubTopic = "ibmw_rpc_req/" + util::UrlEncode(serverMqttId) + "/" + util::UrlEncode(realFuncName);
    }

    MW_TRACE("Mqtt publish to '{}'", mqttPubTopic);
    int rc = MQTTAsync_sendMessage(client_, mqttPubTopic.data(), &pubmsg, NULL);
    if (rc != MQTTASYNC_SUCCESS) [[unlikely]] {
        MW_WARN("publish mqtt msg failed, topic: {}, code: {}", mqttPubTopic, rc);
    }
    return rc;
}

bool MqttRpcDriver::RecordCall(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                               uint32_t& curReqId)
{
    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
    bool ret = client_tool_ptr_->Record(curReqId, timeout, std::shared_ptr(clientCallWrapperPtr));
    if (!ret) [[unlikely]] {
        ret = client_tool_ptr_->RetryRecord(curReqId, timeout, clientCallWrapperPtr, [this] { return req_id_++; });
    }
    return ret;
}

std::shared_ptr<ibmw::util::BufferArrayView> MqttRpcDriver::SerializeRequest(
    runtime::core::service::ServiceMessageFrame& clientCallWrapper, std::string_view serializationType,
    const std::string& mqttSubTopic)
{
    if (serializationType.size() > MAX_UINT8_FIELD_VALUE || mqttSubTopic.size() > MAX_UINT8_FIELD_VALUE) [[unlikely]] {
        CallResultCallback(clientCallWrapper, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
        return nullptr;
    }

    // client req serialization
    auto bufferArrayViewPtr =
        ibmw::runtime::core::service::TrySerializeReqWithCache(clientCallWrapper, serializationType);
    if (!bufferArrayViewPtr) [[unlikely]] {
        // Serialization failed
        CallResultCallback(clientCallWrapper, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
    }
    return bufferArrayViewPtr;
}

bool MqttRpcDriver::CheckRequestSize(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                                     const ibmw_string_view_array_t& metaKeyVals, size_t mqttPkgSize)
{
    if (metaKeyVals.len / META_STRINGS_PER_ENTRY > MAX_UINT8_FIELD_VALUE) [[unlikely]] {
        MW_WARN("Too much context meta, require less than {}, but actually {}.", MAX_UINT8_FIELD_VALUE,
                metaKeyVals.len / META_STRINGS_PER_ENTRY);
        CallResultCallback(clientCallWrapper, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return false;
    }

    if (mqttPkgSize > max_pkg_size_) [[unlikely]] {
        MW_WARN("Mqtt publish failed, pkg is too large, limit {}k, actual {}k", max_pkg_size_ / BYTES_PER_KIB,
                mqttPkgSize / BYTES_PER_KIB);

        CallResultCallback(clientCallWrapper, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
        return false;
    }
    return true;
}

void MqttRpcDriver::CallImpl(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                             std::optional<uint32_t>& recordedReqId)
{
    if (state_.load() != State::kStart) [[unlikely]] {
        MW_WARN("Method can only be called when state is 'Start'.");
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }

    namespace util = ibmw::common::util;

    auto realFuncName = rpc::GetFuncNameWithoutPrefix(clientCallWrapperPtr->info.func_name);

    std::string serverMqttId;
    int qos = 2;
    if (!ResolveCallTarget(*clientCallWrapperPtr, realFuncName, serverMqttId, qos)) {
        return;
    }

    uint32_t curReqId = req_id_++;

    auto serializationType = clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);

    // ibmw_rpc_rsp/client_id/uri
    std::string mqttSubTopic = "ibmw_rpc_rsp/" + util::UrlEncode(client_id_) + "/" + util::UrlEncode(realFuncName);

    auto bufferArrayViewPtr = SerializeRequest(*clientCallWrapperPtr, serializationType, mqttSubTopic);
    if (!bufferArrayViewPtr) [[unlikely]] {
        return;
    }

    // context
    clientCallWrapperPtr->ctx_ref.SetMetaValue("ibmw-from_mqtt_client", client_id_);
    const auto metaKeyVals = clientCallWrapperPtr->ctx_ref.GetMetaKeyValsArray();
    // Fill mqtt package
    size_t mqttPkgSize = 1 + serializationType.size() + 1 + mqttSubTopic.size() + REQ_ID_SIZE +
                         ContextMetaSize(metaKeyVals) + bufferArrayViewPtr->BufferSize();
    if (!CheckRequestSize(*clientCallWrapperPtr, metaKeyVals, mqttPkgSize)) [[unlikely]] {
        return;
    }

    // Record the callbacks and other contents
    if (!RecordCall(clientCallWrapperPtr, curReqId)) [[unlikely]] {
        MW_ERROR("Failed to record msg.");
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        return;
    }
    recordedReqId = curReqId;
    // Fast fail for a call that raced Shutdown(): it would only wait for an
    // answer that can no longer be delivered. A call that slips past this
    // check is completed by its timeout or by the destructor.
    if (state_.load() != State::kStart) [[unlikely]] {
        FailRecordedCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
        return;
    }

    std::vector<char> msgBufVec(mqttPkgSize);
    util::BufferOperator bufOper(msgBufVec.data(), msgBufVec.size());
    WriteRequestPacket(bufOper, RequestHeader{serializationType, mqttSubTopic, curReqId}, metaKeyVals,
                       *bufferArrayViewPtr);

    // send
    if (PublishRequest(msgBufVec, qos, serverMqttId, realFuncName) != MQTTASYNC_SUCCESS) [[unlikely]] {
        // Fail the call now instead of leaving it to the timeout (or forever
        // when no timeout executor is configured) (TRANS-014). The record may
        // already be gone if a timeout raced us.
        FailRecordedCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED);
    }
}

void MqttRpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    // Once the call is recorded, a failure must claim the record first so the
    // result is delivered exactly once, whichever of the answer, the timeout or
    // this path gets there first.
    std::optional<uint32_t> recordedReqId;
    // A throwing client callback must not terminate the process: failures
    // are reported through FailRecordedCall, which does not throw.
    try {
        CallImpl(clientCallWrapperPtr, recordedReqId);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        FailRecordedCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
    } catch (...) {
        MW_ERROR("Mqtt rpc call failed with a non-std exception.");
        FailRecordedCall(*clientCallWrapperPtr, recordedReqId, IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
    }
}

void MqttRpcDriver::FailRecordedCall(runtime::core::service::ServiceMessageFrame& clientCallWrapper,
                                     const std::optional<uint32_t>& recordedReqId, uint32_t code) noexcept
{
    try {
        if (!recordedReqId) {
            CallResultCallback(clientCallWrapper, ibmw::rpc::Status(code));
            return;
        }
        if (auto record = client_tool_ptr_->GetRecord(*recordedReqId)) {
            CallResultCallback(**record, ibmw::rpc::Status(code));
        }
    } catch (...) {
        try {
            MW_ERROR("Client callback threw while reporting a failed call.");
        } catch (...) {
            // A failed log line is not reported again.
        }
    }
}

void MqttRpcDriver::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = getExecutorFunc;
}

void MqttRpcDriver::SubscribeMqttTopic()
{
    // Each reconnect owns a distinct batch. Late callbacks cannot mark a newer
    // connection ready, and callbacks never dereference a destroyed RPC driver.
    const auto batch = std::make_shared<SubscriptionBatch>();
    // Build the immutable topic map before publishing it to readiness readers.
    for (const auto& subInfo : sub_info_vec_) {
        auto& status = (*batch)[subInfo.topic];
        if (!status) {
            status = std::make_shared<SubscriptionStatus>();
        }
        status->pending.fetch_add(1);
    }
    std::atomic_store(&subscriptions_, batch);
    for (auto subInfo : sub_info_vec_) {
        // todo:Replace with MQTTClient_subscribeMany
        MQTTAsync_responseOptions response = MQTTAsync_responseOptions_initializer;
        using Context = std::shared_ptr<SubscriptionStatus>;
        const auto& status = batch->at(subInfo.topic);
        response.context = new Context(status);
        response.onSuccess = [](void* context, MQTTAsync_successData* data) {
            const std::unique_ptr<Context> owner(static_cast<Context*>(context));
            if (!data || data->alt.qos == 128) {
                (*owner)->failed.store(true);
            }
            (*owner)->pending.fetch_sub(1);
        };
        response.onFailure = [](void* context, MQTTAsync_failureData*) {
            const std::unique_ptr<Context> owner(static_cast<Context*>(context));
            (*owner)->failed.store(true);
            (*owner)->pending.fetch_sub(1);
        };
        // A failure only blocks calls that need this subscription.
        int rc = MQTTAsync_subscribe(client_, subInfo.topic.data(), subInfo.qos, &response);
        if (rc != MQTTASYNC_SUCCESS) {
            delete static_cast<Context*>(response.context);
            status->failed.store(true);
            status->pending.fetch_sub(1);
            MW_ERROR("Failed to subscribe mqtt, topic: {} return code: {}", subInfo.topic, rc);
        }
    }
}

void MqttRpcDriver::UnSubscribeMqttTopic()
{
    // todo:Replace with MQTTClient_unsubscribeMany
    for (const auto& subInfo : sub_info_vec_) {
        int rc = MQTTAsync_unsubscribe(client_, subInfo.topic.data(), NULL);
        if (rc != MQTTASYNC_SUCCESS) {
            MW_WARN("Failed to unsubscribe mqtt, topic: {} return code: {}", subInfo.topic, rc);
        }
    }
}

void MqttRpcDriver::ReturnRspWithStatusCode(const std::string& mqttPubTopic, int qos,
                                            std::string_view serializationType, const char* reqIdBuf, uint32_t code)
{
    namespace util = ibmw::common::util;

    std::vector<char> msgBufVec(1 + serializationType.size() + REQ_ID_SIZE + STATUS_CODE_SIZE);
    util::BufferOperator bufOper(msgBufVec.data(), msgBufVec.size());

    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);
    bufOper.SetBuffer(reqIdBuf, REQ_ID_SIZE);
    bufOper.SetUint32(code);

    MQTTAsync_message pubmsg = MQTTAsync_message_initializer;
    pubmsg.payload = msgBufVec.data();
    pubmsg.payloadlen = static_cast<int>(msgBufVec.size());
    pubmsg.qos = qos;
    pubmsg.retained = 0;

    MW_TRACE("Mqtt publish to '{}'", mqttPubTopic);
    int rc = MQTTAsync_sendMessage(client_, mqttPubTopic.data(), &pubmsg, NULL);
    MW_CHECK_WARN(rc == MQTTASYNC_SUCCESS, "publish mqtt msg failed, topic: {}, code: {}", mqttPubTopic, rc);
}

} // namespace ibmw::extensions::mqtt_extension
