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

#include "net_ext/tcp/tcp_transport_driver.h"

#include <limits>
#include <regex>

#include "cpp/util/type_support.h"
#include "net_ext/global.h"
#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "net_ext/meta_filter.h"
#include "net_base/asio_endpoint_parse.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::net_extension::TcpTransportDriver::Options> {
    using Options = ibmw::extensions::net_extension::TcpTransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pubTopicOptions : rhs.pub_topics_options) {
            Node pubTopicOptionsNode;
            pubTopicOptionsNode["topic"] = pubTopicOptions.topic_name;
            pubTopicOptionsNode["server_url_list"] = pubTopicOptions.server_url_list;
            node["publishers"].push_back(pubTopicOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pubTopicOptionsNode : node["publishers"]) {
                auto pubTopicOptions = Options::PubTopicOptions{
                    .topic_name = pubTopicOptionsNode["topic"].as<std::string>(),
                    .server_url_list = pubTopicOptionsNode["server_url_list"].as<std::vector<std::string>>()};

                rhs.pub_topics_options.emplace_back(std::move(pubTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::net_extension {

namespace {
// Uri length and context meta pair count are written with a uint8 length prefix.
constexpr size_t MAX_URI_LENGTH = 255;
constexpr size_t MAX_CONTEXT_META_PAIRS = 255;
// The context meta array stores key and value next to each other.
constexpr size_t META_ARRAY_ITEMS_PER_PAIR = 2;
// Each context meta key and value is written with a uint16 length prefix.
constexpr size_t META_STRING_LEN_PREFIX_SIZE = 2;

// Endpoints of the "tcp://" entries of the to_addr context meta.
std::vector<boost::asio::ip::tcp::endpoint> ParseToAddrEps(const runtime::core::transport::MessageFrame& msgWrapper)
{
    std::string_view toAddr;
    if (msgWrapper.ctx_ref) {
        toAddr = msgWrapper.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_TO_ADDR);
    }
    auto toAddrVec = ibmw::common::util::SplitToVec<std::string>(toAddr, ";");
    std::vector<boost::asio::ip::tcp::endpoint> toAddrServerEpVec;
    for (const auto& toAddr : toAddrVec) {
        constexpr std::string_view tcpPrefix = "tcp://";
        if (!toAddr.starts_with(tcpPrefix)) {
            continue;
        }
        if (auto ep = ibmw::common::net::ParseIpEndpoint<boost::asio::ip::tcp>(
                ibmw::common::net::ExtractUrlAuthority(std::string_view(toAddr).substr(tcpPrefix.size())))) {
            toAddrServerEpVec.emplace_back(*ep);
        } else {
            MW_WARN("Can not parse to_addr: {} for topic: {}", toAddr, msgWrapper.info.topic_name);
        }
    }
    return toAddrServerEpVec;
}

// Determine the data serialization type, first look for ctx. If it is not configured in ctx, use the first
// supported serialization type.
std::string_view PickSerializationType(const runtime::core::transport::MessageFrame& msgWrapper)
{
    auto publishTypeSupportRef = msgWrapper.info.msg_type_support_ref;

    std::string_view serializationType;
    if (msgWrapper.ctx_ref) {
        serializationType = msgWrapper.ctx_ref.GetSerializationType();
    }
    if (serializationType.empty()) {
        serializationType = publishTypeSupportRef.DefaultSerializationType();
    }
    return serializationType;
}

using MetaKeyVals = std::vector<std::pair<std::string, std::string>>;

// context
MetaKeyVals ReadContextMeta(const runtime::core::transport::MessageFrame& msgWrapper)
{
    MetaKeyVals metaKeyVals;
    if (msgWrapper.ctx_ref) {
        auto metaKeyValsArray = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        MW_REQUIRE(metaKeyValsArray.len / META_ARRAY_ITEMS_PER_PAIR <= MAX_CONTEXT_META_PAIRS,
                   "Too much context meta, require less than 255, but actually {}.",
                   metaKeyValsArray.len / META_ARRAY_ITEMS_PER_PAIR);
        metaKeyVals.reserve(metaKeyValsArray.len / META_ARRAY_ITEMS_PER_PAIR);
        for (size_t ii = 0; ii + 1 < metaKeyValsArray.len; ii += META_ARRAY_ITEMS_PER_PAIR) {
            metaKeyVals.emplace_back(std::string(ibmw::util::ToStdStringView(metaKeyValsArray.str_array[ii])),
                                     std::string(ibmw::util::ToStdStringView(metaKeyValsArray.str_array[ii + 1])));
        }
    }
    return metaKeyVals;
}

size_t ContextMetaSize(const MetaKeyVals& metaKeyVals)
{
    size_t contextMetaKvSize = 1;
    for (const auto& [key, val] : metaKeyVals) {
        contextMetaKvSize += META_STRING_LEN_PREFIX_SIZE + key.size();
        contextMetaKvSize += META_STRING_LEN_PREFIX_SIZE + val.size();
    }
    return contextMetaKvSize;
}

void WritePackage(ibmw::common::util::BufferOperator& bufOper, std::string_view pattern,
                  std::string_view serializationType, const MetaKeyVals& metaKeyVals,
                  const ibmw::util::BufferArrayView& bufferArrayView)
{
    namespace util = ibmw::common::util;

    bufOper.SetString(pattern, util::BufferLenType::kUInt8);
    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

    bufOper.SetUint8(static_cast<uint8_t>(metaKeyVals.size()));
    for (const auto& [key, val] : metaKeyVals) {
        bufOper.SetString(key, util::BufferLenType::kUInt16);
        bufOper.SetString(val, util::BufferLenType::kUInt16);
    }

    // data
    const auto* bufferArrayData = bufferArrayView.Data();
    const size_t bufferArrayLen = bufferArrayView.Size();
    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
    }
}

// Get context; framework fields are set afterwards so a peer cannot
// override them.
void ReadPeerMeta(ibmw::common::util::ConstBufferOperator& bufOper, ibmw::transport::Context& ctx)
{
    namespace util = ibmw::common::util;

    size_t ctxNum = bufOper.GetUint8();
    for (size_t ii = 0; ii < ctxNum; ++ii) {
        auto key = bufOper.GetString(util::BufferLenType::kUInt16);
        auto val = bufOper.GetString(util::BufferLenType::kUInt16);
        if (!IsPeerMetaKeyAllowed(key)) {
            continue;
        }
        ctx.SetMetaValue(key, val);
    }
}

boost::asio::awaitable<void> SendCo(ibmw::common::net::AsioTcpClientPool& tcpCliPool,
                                    boost::asio::ip::tcp::endpoint serverEp,
                                    std::shared_ptr<boost::asio::streambuf> msgBufPtr)
{
    ibmw::common::net::AsioTcpClient::Options clientOptions{.svr_ep = serverEp};

    auto cli = co_await tcpCliPool.GetClient(clientOptions);
    if (!cli) [[unlikely]] {
        MW_WARN("Can not get tcp client!");
        co_return;
    }

    cli->SendMsg(msgBufPtr);
}
} // namespace

void TcpTransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Tcp transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
}

void TcpTransportDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void TcpTransportDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    if (tcp_svr_ptr_) {
        tcp_svr_ptr_->Shutdown();
    }

    if (msg_handle_catalog_ptr_) {
        msg_handle_catalog_ptr_->Shutdown();
    }

    tcp_cli_pool_ptr_->Shutdown();
}

bool TcpTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        namespace util = ibmw::common::util;

        const auto& info = sendTypeWrapper.info;

        std::vector<std::string> serverUrlList;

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
            serverUrlList = findOptionItr->server_url_list;
        }

        std::vector<boost::asio::ip::tcp::endpoint> serverEpVec;
        for (const auto& publishAdd : serverUrlList) {
            auto ep = ibmw::common::net::ParseIpEndpoint<boost::asio::ip::tcp>(publishAdd);
            if (!ep) {
                MW_ERROR("Invalid server url: '{}' for topic: {}, expect 'ip:port' or '[ipv6]:port'", publishAdd,
                         info.topic_name);
                return false;
            }
            serverEpVec.emplace_back(*ep);
        }

        pub_cfg_info_map_.emplace(info.topic_name, PubCfgInfo{.server_ep_vec = std::move(serverEpVec)});

        // Check path
        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        MW_REQUIRE(pattern.size() <= MAX_URI_LENGTH, "Too long uri: {}", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool TcpTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        if (!tcp_svr_ptr_) {
            MW_ERROR("Failed to subscribe: please set tcp listen IP and port in the configuration.");
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = messageHandler.info;

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto findItr = tcp_message_handler_map_.find(pattern);
        if (findItr != tcp_message_handler_map_.end()) {
            findItr->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
        msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

        auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();

        tcp_message_handler_map_.emplace(pattern, std::move(msgHandlerToolUniquePtr));

        auto handle = [this, topicName = info.topic_name,
                       msgHandlerToolPtr](const std::shared_ptr<boost::asio::streambuf>& msgBufPtr) {
            auto ctxPtr = std::make_shared<ibmw::transport::Context>(
                ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

            // parse msg buf
            util::ConstBufferOperator bufOper(static_cast<const char*>(msgBufPtr->data().data()), msgBufPtr->size());

            // pattern
            bufOper.GetString(util::BufferLenType::kUInt8);

            std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
            ReadPeerMeta(bufOper, *ctxPtr);

            ctxPtr->SetSerializationType(serializationType);
            ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

            // Get message buf
            auto remainingBuf = bufOper.GetRemainingBuffer();

            msgHandlerToolPtr->DoMessageCallback(ctxPtr, serializationType,
                                                 static_cast<const void*>(remainingBuf.data()), remainingBuf.size());
        };

        msg_handle_catalog_ptr_->RegisterMsgHandle(pattern, std::move(handle));

        MW_INFO("Register tcp handle for transport, uri '{}'", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void TcpTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        namespace util = ibmw::common::util;

        const auto& info = msgWrapper.info;

        auto toAddrServerEpVec = ParseToAddrEps(msgWrapper);

        const std::vector<boost::asio::ip::tcp::endpoint>* serverEpVecToUse = &toAddrServerEpVec;

        // Find from pub_cfg_info_map_
        if (serverEpVecToUse->empty()) {
            auto findItr = pub_cfg_info_map_.find(info.topic_name);
            MW_REQUIRE(findItr != pub_cfg_info_map_.end(), "Can not find pub cfg info for topic: {}", info.topic_name);
            MW_REQUIRE(!findItr->second.server_ep_vec.empty(), "Server url list is empty for topic: {}",
                       info.topic_name);
            serverEpVecToUse = &findItr->second.server_ep_vec;
        }

        std::string_view serializationType = PickSerializationType(msgWrapper);

        // msg serialization
        auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
        MW_REQUIRE(bufferArrayViewPtr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        MetaKeyVals metaKeyVals = ReadContextMeta(msgWrapper);
        size_t contextMetaKvSize = ContextMetaSize(metaKeyVals);

        // Set url
        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        // Fill the content and copy it directly
        auto msgBufPtr = std::make_shared<boost::asio::streambuf>();

        size_t msgSize = bufferArrayViewPtr->BufferSize();

        const size_t pkgSize = 1 + pattern.size() + 1 + serializationType.size() + contextMetaKvSize + msgSize;
        MW_REQUIRE(pkgSize <= std::numeric_limits<uint32_t>::max(),
                   "Package of {} bytes for topic {} exceeds the 4 GiB - 1 limit.", pkgSize, info.topic_name);

        auto buf = msgBufPtr->prepare(pkgSize);

        util::BufferOperator bufOper(static_cast<char*>(buf.data()), buf.size());
        WritePackage(bufOper, pattern, serializationType, metaKeyVals, *bufferArrayViewPtr);

        msgBufPtr->commit(pkgSize);

        for (const auto& serverEp : *serverEpVecToUse) {
            MW_TRACE("Send msg to {}", serverEp.address().to_string());
            boost::asio::co_spawn(*io_ptr_, SendCo(*tcp_cli_pool_ptr_, serverEp, msgBufPtr), boost::asio::detached);
        }

        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

} // namespace ibmw::extensions::net_extension
