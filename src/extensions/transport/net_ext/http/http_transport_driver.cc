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

namespace YAML {
template <>
struct convert<ibmw::extensions::net_extension::HttpTransportDriver::Options> {
    using Options = ibmw::extensions::net_extension::HttpTransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pub_topic_options : rhs.pub_topics_options) {
            Node pub_topic_options_node;
            pub_topic_options_node["topic"] = pub_topic_options.topic_name;
            pub_topic_options_node["server_url_list"] = pub_topic_options.server_url_list;
            node["publishers"].push_back(pub_topic_options_node);
        }

        node["subscribers"] = YAML::Node();
        for (const auto& sub_topic_options : rhs.sub_topics_options) {
            Node sub_topic_options_node;
            sub_topic_options_node["topic"] = sub_topic_options.topic_name;
            node["subscribers"].push_back(sub_topic_options_node);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pub_topic_options_node : node["publishers"]) {
                auto pub_topic_options = Options::PubTopicOptions{
                    .topic_name = pub_topic_options_node["topic"].as<std::string>(),
                    .server_url_list = pub_topic_options_node["server_url_list"].as<std::vector<std::string>>()};

                rhs.pub_topics_options.emplace_back(std::move(pub_topic_options));
            }
        }

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& sub_topic_options_node : node["subscribers"]) {
                auto sub_topic_options =
                    Options::SubTopicOptions{.topic_name = sub_topic_options_node["topic"].as<std::string>()};

                rhs.sub_topics_options.emplace_back(std::move(sub_topic_options));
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
} // namespace

void HttpTransportDriver::Initialize(YAML::Node options_node)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Http transport driver can only be initialized once.");

    if (options_node && !options_node.IsNull()) {
        options_ = options_node.as<Options>();
    }

    options_node = options_;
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

bool HttpTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& send_type_wrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        namespace util = ibmw::common::util;

        const auto& info = send_type_wrapper.info;

        std::vector<std::string> server_url_list;

        auto find_option_itr =
            std::find_if(options_.pub_topics_options.begin(), options_.pub_topics_options.end(),
                         [topic_name = info.topic_name](const Options::PubTopicOptions& pub_option) {
                             try {
                                 return std::regex_match(topic_name.begin(), topic_name.end(),
                                                         std::regex(pub_option.topic_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         pub_option.topic_name, topic_name, e.what());
                                 return false;
                             }
                         });

        if (find_option_itr != options_.pub_topics_options.end()) {
            server_url_list = find_option_itr->server_url_list;
        }

        std::vector<ibmw::common::util::Url<std::string>> server_url_st_vec;
        for (const auto& publish_add : server_url_list) {
            auto url_op = util::ParseUrl<std::string>(publish_add);
            if (url_op) {
                server_url_st_vec.emplace_back(*url_op);
            } else {
                MW_WARN("Can not parse url: {}, topic: {}", publish_add, info.topic_name);
            }
        }

        pub_cfg_info_map_.emplace(info.topic_name, PubCfgInfo{.server_url_st_vec = std::move(server_url_st_vec)});

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool HttpTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& message_handler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        if (!http_svr_ptr_) {
            MW_ERROR("Failed to subscribe: please set http listen IP and port in the configuration.");
            return false;
        }

        namespace asio = boost::asio;
        namespace http = boost::beast::http;
        namespace util = ibmw::common::util;

        const auto& info = message_handler.info;

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto find_itr = http_message_handler_map_.find(pattern);
        if (find_itr != http_message_handler_map_.end()) {
            find_itr->second->AddMessageHandlerWrapper(&message_handler);
            return true;
        }

        auto msg_handler_tool_unique_ptr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
        msg_handler_tool_unique_ptr->AddMessageHandlerWrapper(&message_handler);

        auto* msg_handler_tool_ptr = msg_handler_tool_unique_ptr.get();

        http_message_handler_map_.emplace(pattern, std::move(msg_handler_tool_unique_ptr));

        ibmw::common::net::AsioHttpServer::HttpHandle<http::dynamic_body> http_handle =
            [this, topic_name = info.topic_name, msg_handler_tool_ptr](const http::request<http::dynamic_body>& req,
                                                                       http::response<http::dynamic_body>& rsp,
                                                                       std::chrono::nanoseconds timeout)
            -> asio::awaitable<ibmw::common::net::AsioHttpServer::HttpHandleStatus> {
            // Get the serialization type
            std::string serialization_type;
            auto req_content_type_itr = req.find(http::field::content_type);
            MW_REQUIRE(req_content_type_itr != req.end(), "Http req has no content type.");

            auto req_content_type_boost_sw = req_content_type_itr->value();
            std::string_view req_content_type(req_content_type_boost_sw.data(), req_content_type_boost_sw.size());
            if (ibmw::common::net::HttpMediaTypeIs(req_content_type, "application/json")) {
                serialization_type = "json";
                rsp.set(http::field::content_type, "application/json");
            } else if (ibmw::common::net::HttpMediaTypeIs(req_content_type, "application/cdr")) {
                serialization_type = "cdr";
                rsp.set(http::field::content_type, "application/cdr");
            } else if (ibmw::common::net::HttpMediaTypeIs(req_content_type, "application/ros2")) {
                serialization_type = "ros2";
                rsp.set(http::field::content_type, "application/ros2");
            } else {
                MW_THROW("Http req has invalid content type {}.", req_content_type);
            }

            rsp.keep_alive(req.keep_alive());
            rsp.prepare_payload();

            // context
            auto ctx_ptr = std::make_shared<ibmw::transport::Context>(
                ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

            // Read other fields from http header into context; framework fields are
            // set afterwards so a peer cannot override them.
            for (auto const& field : req) {
                auto key =
                    ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.name_string()));
                if (!IsPeerMetaKeyAllowed(key)) {
                    continue;
                }
                ctx_ptr->SetMetaValue(
                    key, ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.value())));
            }

            ctx_ptr->SetSerializationType(serialization_type);
            ctx_ptr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

            // Get message buf
            const auto& req_beast_buf = req.body().data();
            std::vector<ibmw_buffer_view_t> buffer_view_vec;

            for (auto const buf : boost::beast::buffers_range_ref(req_beast_buf)) {
                buffer_view_vec.emplace_back(
                    ibmw_buffer_view_t{.data = const_cast<void*>(buf.data()), .len = buf.size()});
            }

            ibmw::util::BufferArrayView buffer_array_view(buffer_view_vec);

            msg_handler_tool_ptr->DoMessageCallback(ctx_ptr, serialization_type, buffer_array_view);

            co_return ibmw::common::net::AsioHttpServer::HttpHandleStatus::kOk;
        };

        http_svr_ptr_->RegisterHttpHandleFunc<http::dynamic_body>(pattern, std::move(http_handle));

        MW_INFO("Register http handle for transport, uri '{}'", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void HttpTransportDriver::Send(runtime::core::transport::MessageFrame& msg_wrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        namespace asio = boost::asio;
        namespace http = boost::beast::http;
        namespace util = ibmw::common::util;

        const auto& info = msg_wrapper.info;

        // Parse from to_addr
        std::string_view to_addr;
        if (msg_wrapper.ctx_ref) {
            to_addr = msg_wrapper.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_TO_ADDR);
        }
        auto to_addr_vec = util::SplitToVec<std::string>(to_addr, ";");
        std::vector<util::Url<std::string>> to_addr_server_url_vec;
        for (const auto& to_addr : to_addr_vec) {
            constexpr std::string_view http_prefix = "http://";
            if (!to_addr.starts_with(http_prefix)) {
                continue;
            }
            if (auto url_op =
                    util::ParseUrl<std::string>(to_addr.substr(http_prefix.size()))) { // remove "http://" and parse url
                to_addr_server_url_vec.emplace_back(*url_op);
            } else {
                MW_WARN("Can not parse to_addr: {} for topic: {}", to_addr, info.topic_name);
            }
        }

        const std::vector<util::Url<std::string>>* urls_to_use = &to_addr_server_url_vec;

        // Find from pub_cfg_info_map_
        if (urls_to_use->empty()) {
            auto find_itr = pub_cfg_info_map_.find(info.topic_name);
            MW_REQUIRE(find_itr != pub_cfg_info_map_.end(), "Can not find pub cfg info for topic: {}", info.topic_name);
            MW_REQUIRE(!find_itr->second.server_url_st_vec.empty(), "Server url list is empty for topic: {}",
                       info.topic_name);
            urls_to_use = &find_itr->second.server_url_st_vec;
        }

        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        // http req. The body bytes are shared read-only by all targets; each
        // target gets its own header (Host) so no request is mutated after its
        // coroutine is spawned.
        using ReqType = http::request<http::span_body<const char>>;
        // One allocation holds the request and owns the body, matching the old
        // single-target allocation count; extra targets copy only the header.
        struct OwnedReq {
            explicit OwnedReq(std::string_view target) : req(http::verb::post, target, 11) {}
            ReqType req;
            std::unique_ptr<char[]> body;
        };
        auto owned_ptr = std::make_shared<OwnedReq>(pattern);
        ReqType& base_req = owned_ptr->req;
        base_req.set(http::field::user_agent, "ibmw");

        // Determine the data serialization type, first look for ctx. If it is not configured in ctx, use the first
        // supported serialization type.
        auto publish_type_support_ref = info.msg_type_support_ref;

        std::string_view serialization_type;
        if (msg_wrapper.ctx_ref) {
            serialization_type = msg_wrapper.ctx_ref.GetSerializationType();
        }
        if (serialization_type.empty()) {
            serialization_type = publish_type_support_ref.DefaultSerializationType();
        }

        if (serialization_type == "json") {
            base_req.set(http::field::content_type, "application/json");
        } else if (serialization_type == "cdr") {
            base_req.set(http::field::content_type, "application/cdr");
        } else if (serialization_type == "ros2") {
            base_req.set(http::field::content_type, "application/ros2");
        } else {
            base_req.set(http::field::content_type, "application/" + std::string(serialization_type));
        }

        // Set other context meta fields to http header
        if (msg_wrapper.ctx_ref) {
            auto meta_key_vals_array = msg_wrapper.ctx_ref.GetMetaKeyValsArray();
            for (size_t ii = 0; ii + 1 < meta_key_vals_array.len; ii += META_ARRAY_ITEMS_PER_PAIR) {
                auto key = ibmw::util::ToStdStringView(meta_key_vals_array.str_array[ii]);
                auto val = ibmw::util::ToStdStringView(meta_key_vals_array.str_array[ii + 1]);
                base_req.set(ibmw::common::util::HttpHeaderEncode(key), ibmw::common::util::HttpHeaderEncode(val));
            }
        }

        // msg serialization
        auto buffer_array_view_ptr =
            ibmw::runtime::core::transport::SerializeMsgWithCache(msg_wrapper, serialization_type);
        MW_REQUIRE(buffer_array_view_ptr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serialization_type, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        // Copy the serialized buffers into one contiguous, shared body
        size_t msg_size = buffer_array_view_ptr->BufferSize();
        owned_ptr->body.reset(new char[msg_size]);
        const auto* data = buffer_array_view_ptr->Data();
        for (size_t ii = 0, pos = 0; ii < buffer_array_view_ptr->Size(); ++ii) {
            if (data[ii].len == 0) {
                continue;
            }
            memcpy(owned_ptr->body.get() + pos, data[ii].data, data[ii].len);
            pos += data[ii].len;
        }
        base_req.body() = {owned_ptr->body.get(), msg_size};
        base_req.keep_alive(true);
        base_req.prepare_payload();
        // base_req is complete and never written again once the first coroutine
        // is spawned; later header copies only read it.
        const std::string& base_host = urls_to_use->front().host;
        base_req.set(http::field::host, base_host);

        for (const auto& server_url : *urls_to_use) {
            MW_TRACE("Publish to server_url: {}", server_url.host + ":" + server_url.service);
            // Targets on the base host share base_req (aliasing owned_ptr); other
            // hosts get a header copy and keep owned_ptr alive for the body.
            std::shared_ptr<ReqType> req_ptr;
            if (server_url.host == base_host) {
                req_ptr = std::shared_ptr<ReqType>(owned_ptr, &owned_ptr->req);
            } else {
                req_ptr = std::make_shared<ReqType>(base_req);
                req_ptr->set(http::field::host, server_url.host);
            }
            asio::co_spawn(
                *io_ptr_,
                [this, server_url, req_ptr, owned_ptr]() -> asio::awaitable<void> {
                    try {
                        ibmw::common::net::AsioHttpClient::Options cli_options{.host = server_url.host,
                                                                               .service = server_url.service};

                        auto client_ptr = co_await http_cli_pool_ptr_->GetClient(cli_options);
                        if (!client_ptr) [[unlikely]] {
                            MW_WARN("Can not get http client!");
                            co_return;
                        }

                        auto rsp = co_await client_ptr->HttpSendRecvCo<http::span_body<const char>, http::dynamic_body>(
                            *req_ptr);

                        if (rsp.result() != http::status::ok) {
                            MW_WARN("http transport send get error: {} {}", rsp.result_int(),
                                    std::string(rsp.reason().data(), rsp.reason().size()));
                        }
                    } catch (const std::exception& e) {
                        MW_WARN("http transport send to {}:{} failed: {}", server_url.host, server_url.service,
                                e.what());
                    }
                },
                asio::detached);
        }

        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

} // namespace ibmw::extensions::net_extension
