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

#include "mqtt_ext/mqtt_transport_driver.h"

#include <regex>

#include "cpp/util/type_support.h"
#include "mqtt_ext/global.h"
#include "base/buffer_util.h"
#include "base/url_encode.h"

namespace {
// Highest MQTT QoS level (2 = exactly once).
constexpr int MAX_MQTT_QOS = 2;
// Largest value a uint8 length/count field in the packet header can hold.
constexpr size_t MAX_UINT8_FIELD_VALUE = 255;
// Context meta is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;
// Byte size of the uint16 length prefix written before each meta string.
constexpr size_t UINT16_LEN_PREFIX_SIZE = 2;
} // namespace

namespace YAML {
template <>
struct convert<ibmw::extensions::mqtt_extension::MqttTransportDriver::Options> {
    using Options = ibmw::extensions::mqtt_extension::MqttTransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pubTopicOptions : rhs.pub_topics_options) {
            Node pubTopicOptionsNode;
            pubTopicOptionsNode["topic"] = pubTopicOptions.topic_name;
            pubTopicOptionsNode["qos"] = pubTopicOptions.qos;
            node["publishers"].push_back(pubTopicOptionsNode);
        }

        node["subscribers"] = YAML::Node();
        for (const auto& subTopicOptions : rhs.sub_topics_options) {
            Node subTopicOptionsNode;
            subTopicOptionsNode["topic"] = subTopicOptions.topic_name;
            subTopicOptionsNode["qos"] = subTopicOptions.qos;
            node["subscribers"].push_back(subTopicOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pubTopicOptionsNode : node["publishers"]) {
                int qos = 2;

                if (pubTopicOptionsNode["qos"]) {
                    qos = pubTopicOptionsNode["qos"].as<int>();
                }
                MW_ASSERT(qos >= 0 && qos <= MAX_MQTT_QOS, "Invalid Mqtt qos: {}", qos);

                auto pubTopicOptions =
                    Options::PubTopicOptions{.topic_name = pubTopicOptionsNode["topic"].as<std::string>(), .qos = qos};

                rhs.pub_topics_options.emplace_back(std::move(pubTopicOptions));
            }
        }

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& subTopicOptionsNode : node["subscribers"]) {
                int qos = 2;

                if (subTopicOptionsNode["qos"]) {
                    qos = subTopicOptionsNode["qos"].as<int>();
                }
                MW_ASSERT(qos >= 0 && qos <= MAX_MQTT_QOS, "Invalid Mqtt qos: {}", qos);

                auto subTopicOptions =
                    Options::SubTopicOptions{.topic_name = subTopicOptionsNode["topic"].as<std::string>(), .qos = qos};

                rhs.sub_topics_options.emplace_back(std::move(subTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::mqtt_extension {

void MqttTransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Mqtt transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
}

void MqttTransportDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
    // The extension already waited (bounded) for the first connect attempt.
}

void MqttTransportDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    UnSubscribeMqttTopic();

    msg_handle_catalog_ptr_->Shutdown();
}

bool MqttTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        namespace util = ibmw::common::util;

        const auto& info = sendTypeWrapper.info;

        int qos = 2;

        auto findOptionItr =
            std::find_if(options_.pub_topics_options.begin(), options_.pub_topics_options.end(),
                         [topicName = info.topic_name](const Options::PubTopicOptions& pubOption) {
                             try {
                                 return std::regex_match(topicName.begin(), topicName.end(),
                                                         std::regex(pubOption.topic_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         pubOption.topic_name, topicName, e.what());
                                 return false;
                             }
                         });

        if (findOptionItr != options_.pub_topics_options.end()) {
            qos = findOptionItr->qos;
        }

        pub_cfg_info_map_.emplace(info.topic_name, PubCfgInfo{.qos = qos});

        // Check path
        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        MW_REQUIRE(pattern.size() <= MAX_UINT8_FIELD_VALUE, "Too long uri: {}", pattern);

        MW_INFO("Register publish type to mqtt transport, url: {}", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

namespace {
namespace util = ibmw::common::util;

// True when the configured topic name pattern matches the topic name.
// A bad pattern is logged and does not match.
bool TopicNameMatches(const std::string& topicName, const MqttTransportDriver::Options::SubTopicOptions& subOption)
{
    try {
        return std::regex_match(topicName.begin(), topicName.end(),
                                std::regex(subOption.topic_name, std::regex::ECMAScript));
    } catch (const std::exception& e) {
        MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", subOption.topic_name, topicName,
                e.what());
        return false;
    }
}

// Parses a received mqtt package and hands the message to the subscribers.
void DeliverMessage(const MQTTAsync_message& message, ibmw::runtime::core::transport::MessageHandlerTool& handlerTool,
                    std::string_view driverName)
{
    auto ctxPtr =
        std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

    // parsing mqtt package
    util::ConstBufferOperator bufOper(static_cast<const char*>(message.payload), message.payloadlen);

    std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
    ctxPtr->SetSerializationType(serializationType);

    // Get context
    size_t ctxNum = bufOper.GetUint8();
    for (size_t ii = 0; ii < ctxNum; ++ii) {
        auto key = bufOper.GetString(util::BufferLenType::kUInt16);
        auto val = bufOper.GetString(util::BufferLenType::kUInt16);
        ctxPtr->SetMetaValue(key, val);
    }

    ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, driverName);

    // Get message buf
    auto remainingBuf = bufOper.GetRemainingBuffer();

    handlerTool.DoMessageCallback(ctxPtr, serializationType, static_cast<const void*>(remainingBuf.data()),
                                  remainingBuf.size());
}

// Byte size of the context meta block: count byte plus length-prefixed strings.
inline size_t ContextMetaSize(const ibmw_string_view_array_t& metaKeyVals)
{
    size_t contextMetaKvSize = 1;
    for (size_t ii = 0; ii < metaKeyVals.len; ++ii) {
        contextMetaKvSize += (UINT16_LEN_PREFIX_SIZE + metaKeyVals.str_array[ii].len);
    }
    return contextMetaKvSize;
}

// Writes a data packet: serialization type, context meta and the serialized message.
inline void WritePacket(util::BufferOperator& bufOper, std::string_view serializationType,
                        const ibmw_string_view_array_t& metaKeyVals, const ibmw::util::BufferArrayView& bufferArray)
{
    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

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
// Determine the data serialization type, first look for ctx. If it is not configured in ctx, use the first
// supported serialization type.
inline std::string_view PickSerializationType(ibmw::runtime::core::transport::MessageFrame& msgWrapper)
{
    const auto& publishTypeSupportRef = msgWrapper.info.msg_type_support_ref;

    // The context is optional: without one, no meta data is sent.
    std::string_view serializationType;
    if (msgWrapper.ctx_ref) {
        serializationType = msgWrapper.ctx_ref.GetSerializationType();
    }
    if (serializationType.empty()) {
        serializationType = publishTypeSupportRef.DefaultSerializationType();
    }
    return serializationType;
}
} // namespace

bool MqttTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
        // Checked before any side effect: a rejected registration must not
        // leave a handler entry or a subscription without a catalog handle.
        MW_REQUIRE(!msg_handle_catalog_ptr_->IsSealed(),
                   "Mqtt subscriptions can only be registered before the engine starts.");

        namespace util = ibmw::common::util;

        const auto& info = messageHandler.info;

        int qos = 2;

        auto findOptionItr = std::find_if(options_.sub_topics_options.begin(), options_.sub_topics_options.end(),
                                          [&info](const Options::SubTopicOptions& subOption) {
                                              return TopicNameMatches(info.topic_name, subOption);
                                          });

        if (findOptionItr != options_.sub_topics_options.end()) {
            qos = findOptionItr->qos;
        }

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto findItr = message_handler_map_.find(pattern);
        if (findItr != message_handler_map_.end()) {
            findItr->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
        msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

        auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();

        message_handler_map_.emplace(pattern, std::move(msgHandlerToolUniquePtr));

        auto handle = [this, topicName = info.topic_name, msgHandlerToolPtr](MQTTAsync_message* message) {
            DeliverMessage(*message, *msgHandlerToolPtr, Name());
        };

        msg_handle_catalog_ptr_->RegisterMsgHandle(pattern, std::move(handle));

        sub_info_vec_.emplace_back(MqttSubInfo{pattern, qos});

        MW_INFO("Register mqtt handle for transport, uri '{}'", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void MqttTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        namespace util = ibmw::common::util;

        const auto& info = msgWrapper.info;

        int qos = 2;

        auto findItr = pub_cfg_info_map_.find(info.topic_name);
        if (findItr != pub_cfg_info_map_.end()) {
            qos = findItr->second.qos;
        }

        const std::string_view serializationType = PickSerializationType(msgWrapper);

        // msg serialization
        auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
        MW_REQUIRE(bufferArrayViewPtr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        // context
        ibmw_string_view_array_t metaKeyVals{};
        if (msgWrapper.ctx_ref) {
            metaKeyVals = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        }
        MW_REQUIRE(metaKeyVals.len / META_STRINGS_PER_ENTRY <= MAX_UINT8_FIELD_VALUE,
                   "Too much context meta, require less than {}, but actually {}.", MAX_UINT8_FIELD_VALUE,
                   metaKeyVals.len / META_STRINGS_PER_ENTRY);

        size_t mqttPkgSize =
            1 + serializationType.size() + ContextMetaSize(metaKeyVals) + bufferArrayViewPtr->BufferSize();

        MW_REQUIRE(mqttPkgSize <= max_pkg_size_,
                   "Mqtt publish failed, pkg is too large, limit {} bytes, actual {} bytes", max_pkg_size_,
                   mqttPkgSize);

        std::vector<char> msgBufVec(mqttPkgSize);

        util::BufferOperator bufOper(msgBufVec.data(), msgBufVec.size());
        WritePacket(bufOper, serializationType, metaKeyVals, *bufferArrayViewPtr);

        MQTTAsync_message pubmsg = MQTTAsync_message_initializer;
        pubmsg.payload = msgBufVec.data();
        pubmsg.payloadlen = static_cast<int>(msgBufVec.size()); // <= max_pkg_size_ <= INT_MAX
        pubmsg.qos = qos;
        pubmsg.retained = 0;

        // Set url
        std::string mqttPubTopic =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        MW_TRACE("Mqtt publish to '{}'", mqttPubTopic);
        int rc = MQTTAsync_sendMessage(client_, mqttPubTopic.data(), &pubmsg, NULL);
        MW_CHECK_WARN(rc == MQTTASYNC_SUCCESS, "publish mqtt msg failed, topic: {}, code: {}", mqttPubTopic, rc);
        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void MqttTransportDriver::SubscribeMqttTopic()
{
    for (auto subInfo : sub_info_vec_) {
        // todo:Replace with MQTTClient_subscribeMany
        int rc = MQTTAsync_subscribe(client_, subInfo.topic.data(), subInfo.qos, NULL);
        if (rc != MQTTASYNC_SUCCESS) {
            MW_ERROR("Failed to subscribe mqtt, topic: {} return code: {}", subInfo.topic, rc);
        }
    }
}

void MqttTransportDriver::UnSubscribeMqttTopic()
{
    // todo:Replace with MQTTClient_unsubscribeMany
    for (const auto& subInfo : sub_info_vec_) {
        int rc = MQTTAsync_unsubscribe(client_, subInfo.topic.data(), NULL);
        if (rc != MQTTASYNC_SUCCESS) {
            MW_WARN("Failed to unsubscribe mqtt, topic: {} return code: {}", subInfo.topic, rc);
        }
    }
}
} // namespace ibmw::extensions::mqtt_extension
