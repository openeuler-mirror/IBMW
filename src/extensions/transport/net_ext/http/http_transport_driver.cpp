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

#include "net_ext/http/http_transport_driver.h"
#include "c/transport/transport_context_base.h"
#include "cpp/util/type_support.h"
#include "net_ext/global.h"
#include "base/url_encode.h"
#include "net_base/http_media_type.h"
#include "net_ext/meta_filter.h"

#include <algorithm>
#include <array>

namespace YAML {
template <>
struct convert<ibmw::extensions::net_extension::HttpTransportDriver::Options> {
    using Options = ibmw::extensions::net_extension::HttpTransportDriver::Options;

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

        node["subscribers"] = YAML::Node();
        for (const auto& subTopicOptions : rhs.sub_topics_options) {
            Node subTopicOptionsNode;
            subTopicOptionsNode["topic"] = subTopicOptions.topic_name;
            node["subscribers"].push_back(subTopicOptionsNode);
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

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& subTopicOptionsNode : node["subscribers"]) {
                auto subTopicOptions =
                    Options::SubTopicOptions{.topic_name = subTopicOptionsNode["topic"].as<std::string>()};

                rhs.sub_topics_options.emplace_back(std::move(subTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::net_extension {

namespace {
// The context meta array stores key and value next to each other.
constexpr size_t META_ARRAY_ITEMS_PER_PAIR = 2;
// HTTP/1.1 in beast's version notation.
constexpr unsigned HTTP_VERSION_11 = 11;

namespace asio = boost::asio;
namespace http = boost::beast::http;
using HttpHandleStatus = ibmw::common::net::AsioHttpServer::HttpHandleStatus;
using DynRequest = http::request<http::dynamic_body>;
using DynResponse = http::response<http::dynamic_body>;

// HTTP content types and the serialization types they carry.
struct MediaTypeEntry {
    std::string_view content_type;
    std::string_view serialization_type;
};
constexpr std::array<MediaTypeEntry, 3> kMediaTypes{{
    {"application/json", "json"},
    {"application/cdr", "cdr"},
    {"application/ros2", "ros2"},
}};

const MediaTypeEntry* FindByContentType(std::string_view contentType)
{
    for (const auto& entry : kMediaTypes) {
        if (ibmw::common::net::HttpMediaTypeIs(contentType, entry.content_type)) {
            return &entry;
        }
    }
    return nullptr;
}

// Read other fields from http header into context; framework fields are
// set afterwards so a peer cannot override them.
void ReadPeerMeta(const DynRequest& req, ibmw::transport::Context& ctx)
{
    for (auto const& field : req) {
        auto key = ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.name_string()));
        if (!IsPeerMetaKeyAllowed(key)) {
            continue;
        }
        ctx.SetMetaValue(key, ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.value())));
    }
}

// http req. The body bytes are shared read-only by all targets; each
// target gets its own header (Host) so no request is mutated after its
// coroutine is spawned.
using ReqType = http::request<http::span_body<const char>>;
// One allocation holds the request and owns the body, matching the old
// single-target allocation count; extra targets copy only the header.
struct OwnedReq {
    explicit OwnedReq(std::string_view target) : req(http::verb::post, target, HTTP_VERSION_11) {}
    ReqType req;
    std::unique_ptr<char[]> body;
};

// Urls of the "http://" entries of the to_addr context meta.
std::vector<ibmw::common::util::Url<std::string>> ParseToAddrUrls(
    const runtime::core::transport::MessageFrame& msgWrapper)
{
    namespace util = ibmw::common::util;

    std::string_view toAddr;
    if (msgWrapper.ctx_ref) {
        toAddr = msgWrapper.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_TO_ADDR);
    }
    auto toAddrVec = util::SplitToVec<std::string>(toAddr, ";");
    std::vector<util::Url<std::string>> toAddrServerUrlVec;
    for (const auto& toAddr : toAddrVec) {
        constexpr std::string_view httpPrefix = "http://";
        if (!toAddr.starts_with(httpPrefix)) {
            continue;
        }
        if (auto urlOp =
                util::ParseUrl<std::string>(toAddr.substr(httpPrefix.size()))) { // remove "http://" and parse url
            toAddrServerUrlVec.emplace_back(*urlOp);
        } else {
            MW_WARN("Can not parse to_addr: {} for topic: {}", toAddr, msgWrapper.info.topic_name);
        }
    }
    return toAddrServerUrlVec;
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

void SetContentType(ReqType& req, std::string_view serializationType)
{
    for (const auto& entry : kMediaTypes) {
        if (serializationType == entry.serialization_type) {
            req.set(http::field::content_type, ibmw::common::net::ToBeastStringView(entry.content_type));
            return;
        }
    }
    req.set(http::field::content_type, "application/" + std::string(serializationType));
}

// Set other context meta fields to http header
void SetMetaHeaders(ReqType& req, const runtime::core::transport::MessageFrame& msgWrapper)
{
    if (!msgWrapper.ctx_ref) {
        return;
    }
    auto metaKeyValsArray = msgWrapper.ctx_ref.GetMetaKeyValsArray();
    for (size_t ii = 0; ii + 1 < metaKeyValsArray.len; ii += META_ARRAY_ITEMS_PER_PAIR) {
        auto key = ibmw::util::ToStdStringView(metaKeyValsArray.str_array[ii]);
        auto val = ibmw::util::ToStdStringView(metaKeyValsArray.str_array[ii + 1]);
        req.set(ibmw::common::util::HttpHeaderEncode(key), ibmw::common::util::HttpHeaderEncode(val));
    }
}

// Copy the serialized buffers into one contiguous, shared body
void SetSharedBody(OwnedReq& owned, const ibmw::util::BufferArrayView& src)
{
    size_t msgSize = src.BufferSize();
    owned.body.reset(new char[msgSize]);
    const auto* data = src.Data();
    for (size_t ii = 0, pos = 0; ii < src.Size(); ++ii) {
        if (data[ii].len == 0) {
            continue;
        }
        std::copy_n(static_cast<const char*>(data[ii].data), data[ii].len, owned.body.get() + pos);
        pos += data[ii].len;
    }
    owned.req.body() = {owned.body.get(), msgSize};
}

// ownedPtr keeps the shared body alive while reqPtr is sent.
asio::awaitable<void> PublishCo(ibmw::common::net::AsioHttpClientPool& httpCliPool,
                                ibmw::common::util::Url<std::string> serverUrl, std::shared_ptr<ReqType> reqPtr,
                                [[maybe_unused]] std::shared_ptr<OwnedReq> ownedPtr)
{
    try {
        ibmw::common::net::AsioHttpClient::Options cliOptions{.host = serverUrl.host, .service = serverUrl.service};

        auto clientPtr = co_await httpCliPool.GetClient(cliOptions);
        if (!clientPtr) [[unlikely]] {
            MW_WARN("Can not get http client!");
            co_return;
        }

        auto rsp = co_await clientPtr->HttpSendRecvCo<http::span_body<const char>, http::dynamic_body>(*reqPtr);

        if (rsp.result() != http::status::ok) {
            MW_WARN("http transport send get error: {} {}", rsp.result_int(),
                    std::string(rsp.reason().data(), rsp.reason().size()));
        }
    } catch (const std::exception& e) {
        MW_WARN("http transport send to {}:{} failed: {}", serverUrl.host, serverUrl.service, e.what());
    }
}
} // namespace

void HttpTransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Http transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
}

void HttpTransportDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void HttpTransportDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    if (http_svr_ptr_) {
        http_svr_ptr_->Shutdown();
    }

    http_cli_pool_ptr_->Shutdown();
}

bool HttpTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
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

        std::vector<ibmw::common::util::Url<std::string>> serverUrlStVec;
        for (const auto& publishAdd : serverUrlList) {
            auto urlOp = util::ParseUrl<std::string>(publishAdd);
            if (urlOp) {
                serverUrlStVec.emplace_back(*urlOp);
            } else {
                MW_WARN("Can not parse url: {}, topic: {}", publishAdd, info.topic_name);
            }
        }

        pub_cfg_info_map_.emplace(info.topic_name, PubCfgInfo{.server_url_st_vec = std::move(serverUrlStVec)});

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool HttpTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        if (!http_svr_ptr_) {
            MW_ERROR("Failed to subscribe: please set http listen IP and port in the configuration.");
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = messageHandler.info;

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto findItr = http_message_handler_map_.find(pattern);
        if (findItr != http_message_handler_map_.end()) {
            findItr->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
        msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

        auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();

        http_message_handler_map_.emplace(pattern, std::move(msgHandlerToolUniquePtr));

        ibmw::common::net::AsioHttpServer::HttpHandle<http::dynamic_body> httpHandle =
            [this, msgHandlerToolPtr](const DynRequest& req, DynResponse& rsp,
                                      [[maybe_unused]] std::chrono::nanoseconds timeout) {
                return HandleMessageRequest(*msgHandlerToolPtr, req, rsp);
            };

        http_svr_ptr_->RegisterHttpHandleFunc<http::dynamic_body>(pattern, std::move(httpHandle));

        MW_INFO("Register http handle for transport, uri '{}'", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

asio::awaitable<HttpHandleStatus> HttpTransportDriver::HandleMessageRequest(
    ibmw::runtime::core::transport::MessageHandlerTool& msgHandlerTool, const DynRequest& req, DynResponse& rsp)
{
    // Get the serialization type
    auto reqContentTypeItr = req.find(http::field::content_type);
    MW_REQUIRE(reqContentTypeItr != req.end(), "Http req has no content type.");

    std::string_view reqContentType = ibmw::common::net::ToStdStringView(reqContentTypeItr->value());
    const auto* mediaType = FindByContentType(reqContentType);
    if (mediaType == nullptr) {
        MW_THROW("Http req has invalid content type {}.", reqContentType);
    }
    std::string serializationType(mediaType->serialization_type);
    rsp.set(http::field::content_type, ibmw::common::net::ToBeastStringView(mediaType->content_type));

    rsp.keep_alive(req.keep_alive());
    rsp.prepare_payload();

    // context
    auto ctxPtr =
        std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

    ReadPeerMeta(req, *ctxPtr);
    ctxPtr->SetSerializationType(serializationType);
    ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

    // Get message buf
    std::vector<ibmw_buffer_view_t> bufferViewVec;
    for (auto const buf : boost::beast::buffers_range_ref(req.body().data())) {
        bufferViewVec.emplace_back(ibmw_buffer_view_t{.data = buf.data(), .len = buf.size()});
    }

    ibmw::util::BufferArrayView bufferArrayView(bufferViewVec);

    msgHandlerTool.DoMessageCallback(ctxPtr, serializationType, bufferArrayView);

    co_return HttpHandleStatus::kOk;
}

void HttpTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        namespace util = ibmw::common::util;

        const auto& info = msgWrapper.info;

        // Parse from to_addr
        auto toAddrServerUrlVec = ParseToAddrUrls(msgWrapper);

        const std::vector<util::Url<std::string>>* urlsToUse = &toAddrServerUrlVec;

        // Find from pub_cfg_info_map_
        if (urlsToUse->empty()) {
            auto findItr = pub_cfg_info_map_.find(info.topic_name);
            MW_REQUIRE(findItr != pub_cfg_info_map_.end(), "Can not find pub cfg info for topic: {}", info.topic_name);
            MW_REQUIRE(!findItr->second.server_url_st_vec.empty(), "Server url list is empty for topic: {}",
                       info.topic_name);
            urlsToUse = &findItr->second.server_url_st_vec;
        }

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto ownedPtr = std::make_shared<OwnedReq>(pattern);
        ReqType& baseReq = ownedPtr->req;
        baseReq.set(http::field::user_agent, "ibmw");

        std::string_view serializationType = PickSerializationType(msgWrapper);
        SetContentType(baseReq, serializationType);
        SetMetaHeaders(baseReq, msgWrapper);

        // msg serialization
        auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
        MW_REQUIRE(bufferArrayViewPtr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        SetSharedBody(*ownedPtr, *bufferArrayViewPtr);
        baseReq.keep_alive(true);
        baseReq.prepare_payload();
        // base_req is complete and never written again once the first coroutine
        // is spawned; later header copies only read it.
        const std::string& baseHost = urlsToUse->front().host;
        baseReq.set(http::field::host, baseHost);

        for (const auto& serverUrl : *urlsToUse) {
            MW_TRACE("Publish to server_url: {}", serverUrl.host + ":" + serverUrl.service);
            // Targets on the base host share base_req (aliasing owned_ptr); other
            // hosts get a header copy and keep owned_ptr alive for the body.
            std::shared_ptr<ReqType> reqPtr;
            if (serverUrl.host == baseHost) {
                reqPtr = std::shared_ptr<ReqType>(ownedPtr, &ownedPtr->req);
            } else {
                reqPtr = std::make_shared<ReqType>(baseReq);
                reqPtr->set(http::field::host, serverUrl.host);
            }
            asio::co_spawn(*io_ptr_, PublishCo(*http_cli_pool_ptr_, serverUrl, reqPtr, ownedPtr), asio::detached);
        }

        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

} // namespace ibmw::extensions::net_extension
