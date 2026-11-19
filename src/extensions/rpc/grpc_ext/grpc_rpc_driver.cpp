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

#include "grpc_ext/grpc_rpc_driver.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <strings.h>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <unordered_map>
#include <vector>

#include <boost/asio.hpp>
#include <boost/asio/any_completion_handler.hpp>

#include "c/service/rpc_context_base.h"
#include "c/service/rpc_status_base.h"
#include "c/util/buffer_base.h"
#include "cpp/service/rpc_context.h"
#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "engine/service/service_driver_tools.h"
#include "engine/service/service_message_frame.h"
#include "engine/core_types.h"
#include "grpc_ext/client/options.h"
#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/grpc/message.h"
#include "grpc_ext/grpc/status.h"
#include "grpc_ext/grpc/timeout.h"
#include "grpc_ext/http2/request.h"
#include "grpc_ext/http2/response.h"
#include "base/log_util.h"
#include "base/url_parser.h"
#include "net_base/peer_meta_filter.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::grpc_extension::GrpcRpcDriver::Options> {
    using Options = ibmw::extensions::grpc_extension::GrpcRpcDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["clients"] = YAML::Node();
        for (const auto& clientOptions : rhs.clients_options) {
            Node clientOptionsNode;
            clientOptionsNode["func_name"] = clientOptions.func_name;
            clientOptionsNode["server_url"] = clientOptions.server_url;
            node["clients"].push_back(clientOptionsNode);
        }

        node["servers"] = YAML::Node();
        for (const auto& serverOptions : rhs.servers_options) {
            Node serverOptionsNode;
            serverOptionsNode["func_name"] = serverOptions.func_name;
            node["servers"].push_back(serverOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["clients"] && node["clients"].IsSequence()) {
            for (const auto& clientOptionsNode : node["clients"]) {
                auto clientOptions =
                    Options::ClientOptions{.func_name = clientOptionsNode["func_name"].as<std::string>(),
                                           .server_url = clientOptionsNode["server_url"].as<std::string>()};

                rhs.clients_options.emplace_back(std::move(clientOptions));
            }
        }

        if (node["servers"] && node["servers"].IsSequence()) {
            for (const auto& serverOptionsNode : node["servers"]) {
                auto serverOptions =
                    Options::ServerOptions{.func_name = serverOptionsNode["func_name"].as<std::string>()};

                rhs.servers_options.emplace_back(std::move(serverOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::grpc_extension {

namespace asio = boost::asio;
namespace util = ibmw::common::util;
namespace chrono = std::chrono;

using ibmw::runtime::core::util::GetIbmwVersion;

namespace {

// Metadata is a flat array of key, value, key, value, ...
constexpr size_t META_KEY_VALUE_STRIDE = 2;

void CheckGrpcMessageBody(const http2::SimpleBuffer& buffer)
{
    auto bodyStrView = buffer.GetStringView();
    std::optional<grpc::GrpcMessagePrefix> prefix = grpc::ParseGrpcMessagePrefix(bodyStrView);
    MW_REQUIRE(prefix, "Http2 request body is not a valid grpc message, body_len: {}", bodyStrView.size());
    MW_REQUIRE(prefix->compression_flag == 0, "Not support grpc compression Now");
    MW_REQUIRE(bodyStrView.size() == grpc::kGrpcMessagePrefixSize + prefix->message_length,
               "Http2 request body size not equal to grpc message length");
}

void CheckGrpcReqHeaders(const http2::RequestPtr& req)
{
    // Check the te, must be trailers
    if (auto teItr = req->GetHeaders().find("te"); teItr == req->GetHeaders().end()) {
        MW_THROW("te is not set for grpc");
    } else if (teItr->second != "trailers") {
        MW_THROW("te is {}, which is not supported", teItr->second);
    }

    // Check the method, must be POST
    MW_REQUIRE(req->GetMethod() == "POST", "Method is {}, which is not supported", req->GetMethod());

    // Check the scheme: only http is supported, https is not implemented.
    MW_REQUIRE(req->GetUrl().protocol == "http", "Scheme is {}, which is not supported", req->GetUrl().protocol);
}

} // namespace

void GrpcRpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_DEBUG("Initialize grpc service driver.");

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Http Service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
    if (http2_svr_ptr_) {
        http2_svr_ptr_->RegisterHttpHandleFunc(
            ibmw::discovery::service_protocol::kGrpcPath,
            [catalog = discovery_catalog_](const http2::RequestPtr& req,
                                           http2::ResponsePtr& rsp) -> boost::asio::awaitable<void> {
                try {
                    if (req->GetMethod() != "POST" ||
                        ibmw::discovery::service_protocol::GrpcPayload(req->GetBody().GetStringView()) != "{}") {
                        rsp->AddTrailer("grpc-status", "3");
                    } else {
                        rsp->Write(ibmw::discovery::service_protocol::GrpcFrame(catalog->Encode()));
                        rsp->AddTrailer("grpc-status", "0");
                    }
                } catch (const std::exception&) {
                    rsp->AddTrailer("grpc-status", "13");
                }
                co_return;
            });
    }
}

void GrpcRpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void GrpcRpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }
}

bool GrpcRpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        if (!http2_svr_ptr_) {
            MW_ERROR("Failed to register service function: please set grpc listen IP and port in the configuration.");
            return false;
        }

        const auto& funcName = serviceFuncWrapper.info.func_name;

        MW_DEBUG("Register service func: {}", funcName);
        if (!funcName.starts_with("cdr:") && !funcName.starts_with("dds:") && !funcName.starts_with("ros2:") &&
            !funcName.starts_with("json:")) {
            MW_ERROR("Service func name should start with 'cdr:', 'dds:', 'ros2:' or 'json:'.");
            return false;
        }

        // cdr:/ibmw.protocols.example.ExampleService/GetBarData -> /ibmw.protocols.example.ExampleService/GetBarData
        // dds:/ibmw.protocols.example.ExampleService/GetBarData -> /ibmw.protocols.example.ExampleService/GetBarData
        // ros2:/example_ros2/srv/RosTestRpc -> /example_ros2/srv/RosTestRpc
        auto pattern = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
        auto serviceInfo = serviceFuncWrapper.info;
        auto serviceFunc = serviceFuncWrapper.service_func;

        extensions::grpc_extension::server::HttpHandle httpHandle =
            [this, serviceInfo = std::move(serviceInfo), serviceFunc = std::move(serviceFunc)](
                const http2::RequestPtr& req, http2::ResponsePtr& rsp) -> boost::asio::awaitable<void> {
            MW_TRACE("Http2 handle for service, path: {}", req->GetUrl().path);

            CheckGrpcReqHeaders(req);
            CheckGrpcMessageBody(req->GetBody());

            auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
                runtime::core::service::ServiceMessageFrame{.info = serviceInfo});

            auto ctxPtr = std::make_shared<rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
            serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

            // Set the serialization type
            auto contentTypeItr = req->GetHeaders().find("content-type");
            MW_REQUIRE(contentTypeItr != req->GetHeaders().end(), "content-type is not set for grpc");

            static const std::unordered_map<std::string_view, std::string_view> kContentTypeToSerializationTypeMap = {
                {"application/grpc+json", "json"},
                {"application/grpc+json charset=utf-8", "json"},
                {"application/grpc", "cdr"},
                {"application/grpc+proto", "cdr"},
                {"application/grpc+ros2", "ros2"}};

            auto findItr = kContentTypeToSerializationTypeMap.find(contentTypeItr->second);
            MW_REQUIRE(findItr != kContentTypeToSerializationTypeMap.end(), "Unsupported content-type: {}",
                       contentTypeItr->second);
            ctxPtr->SetSerializationType(findItr->second);

            // Set the metadata. Peer headers must not override framework "ibmw-" keys.
            for (const auto& [key, value] : req->GetHeaders()) {
                MW_DEBUG("Http2 handle for service, key: {}, value: {}", key, http2::LoggableHeaderValue(key, value));
                // Remote-Endpoint is set by the server; HTTP/2 peers can only send
                // the lower-case spelling, which would shadow it for readers that
                // compare case-insensitively.
                if (!ibmw::common::net::IsPeerMetaKeyAllowed(key) ||
                    (key.size() == http2::kRemoteEndpointKey.size() && key != http2::kRemoteEndpointKey &&
                     strncasecmp(key.data(), http2::kRemoteEndpointKey.data(), key.size()) == 0)) [[unlikely]] {
                    MW_DEBUG("Ignore reserved meta key from peer: {}", key);
                    continue;
                }
                ctxPtr->SetMetaValue(key, value);
            }
            ctxPtr->SetFunctionName(serviceInfo.func_name);
            ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, Name());

            // Parse the timeout
            const auto& reqHeaders = req->GetHeaders();
            chrono::nanoseconds timeout = grpc::kDefaultTimeout;
            if (auto timeoutItr = reqHeaders.find("grpc-timeout"); timeoutItr != reqHeaders.end()) {
                auto timeoutStr = timeoutItr->second;
                std::optional<chrono::nanoseconds> timeoutNs = grpc::ParseTimeout(timeoutStr);
                if (timeoutNs) {
                    timeout = *timeoutNs;
                } else {
                    MW_WARN("Invalid grpc-timeout: {}, using default timeout: {}s", timeoutStr, timeout.count());
                }
            }
            ctxPtr->SetTimeout(timeout);

            // Skip the grpc compression flag and length prefix
            auto bodyStrView = req->GetBody().GetStringView();
            bodyStrView.remove_prefix(grpc::kGrpcMessagePrefixSize);

            // Deserialize the request
            std::vector<ibmw_buffer_view_t> bufferViewVec;
            bufferViewVec.push_back({.data = bodyStrView.data(), .len = bodyStrView.size()});
            auto bufferArrayView = ibmw_buffer_array_view_t{.data = bufferViewVec.data(), .len = bufferViewVec.size()};

            auto serviceReqPtr = serviceInfo.req_type_support_ref.CreateSharedPtr();
            serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

            bool deserializeRet = serviceInfo.req_type_support_ref.Deserialize(ctxPtr->GetSerializationType(),
                                                                               bufferArrayView, serviceReqPtr.get());
            MW_REQUIRE(deserializeRet, "Http2 request deserialize failed.");
            auto serviceRspPtr = serviceInfo.rsp_type_support_ref.CreateSharedPtr();
            serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

            // The callback may run on any thread, before or after this coroutine
            // suspends, and after it gave up. All hand-over goes through CallState
            // under its mutex: whoever finishes the call first (answer or timeout)
            // takes the suspended coroutine's handler and resumes it. Only this
            // coroutine touches the timer and the http2 response (EXT-004).
            struct CallState {
                std::mutex mutex;
                std::atomic<bool> finished{false}; // written under mutex; also read as a hint
                uint32_t ret_code = 0;
                std::shared_ptr<ibmw::util::BufferArrayView> rsp_buf;
                boost::asio::any_completion_handler<void()> waiter;
            };
            auto callState = std::make_shared<CallState>();

            const auto deadline = timeout >= chrono::steady_clock::time_point::max() - chrono::steady_clock::now()
                                      ? chrono::steady_clock::time_point::max()
                                      : chrono::steady_clock::now() + timeout;

            // Resumes the coroutine on its io_context. If that is already gone the
            // coroutine frame is leaked: destroying it here would touch dead services.
            auto resume = [](const std::weak_ptr<boost::asio::io_context>& ioWeak,
                             boost::asio::any_completion_handler<void()> waiter) {
                if (auto io = ioWeak.lock()) {
                    boost::asio::post(io->get_executor(), std::move(waiter));
                } else {
                    new boost::asio::any_completion_handler<void()>(std::move(waiter));
                }
            };

            serviceInvokeWrapperPtr->callback = [serviceInvokeWrapperPtr, ctxPtr, serviceReqPtr, serviceRspPtr,
                                                 serializationType = std::string(ctxPtr->GetSerializationType()),
                                                 ioWeak = std::weak_ptr<boost::asio::io_context>(io_ptr_), resume,
                                                 callState](ibmw::rpc::Status status) {
                // Abandoned (timed out): skip the serialization.
                if (callState->finished.load(std::memory_order_relaxed)) {
                    return;
                }

                uint32_t retCode = 0;
                std::shared_ptr<ibmw::util::BufferArrayView> rspBuf;
                if (!status.OK()) [[unlikely]] {
                    retCode = status.Code();
                } else {
                    rspBuf = ibmw::runtime::core::service::TrySerializeRspWithCache(*serviceInvokeWrapperPtr,
                                                                                    serializationType);
                    if (!rspBuf) [[unlikely]] {
                        retCode = IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED;
                    }
                }

                boost::asio::any_completion_handler<void()> waiter;
                {
                    std::lock_guard lock(callState->mutex);
                    if (callState->finished.load(std::memory_order_relaxed)) {
                        return;
                    }
                    callState->finished.store(true, std::memory_order_relaxed);
                    callState->ret_code = retCode;
                    callState->rsp_buf = std::move(rspBuf);
                    waiter = std::move(callState->waiter);
                }
                if (waiter) {
                    resume(ioWeak, std::move(waiter));
                }
            }; // service_invoke_wrapper_ptr->callback

            serviceFunc(serviceInvokeWrapperPtr);

            // A synchronous answer (the common case) needs no wait at all.
            if (!callState->finished.load(std::memory_order_acquire)) {
                std::optional<boost::asio::steady_timer> timer;
                if (deadline != chrono::steady_clock::time_point::max()) {
                    timer.emplace(*io_ptr_, deadline);
                    timer->async_wait([callState, ioWeak = std::weak_ptr<boost::asio::io_context>(io_ptr_),
                                       resume](const boost::system::error_code& ec) {
                        if (ec) {
                            return; // cancelled: the call finished first
                        }
                        boost::asio::any_completion_handler<void()> waiter;
                        {
                            std::lock_guard lock(callState->mutex);
                            if (callState->finished.load(std::memory_order_relaxed)) {
                                return;
                            }
                            callState->finished.store(true, std::memory_order_relaxed);
                            callState->ret_code = IBMW_RPC_STATUS_TIMEOUT;
                            waiter = std::move(callState->waiter);
                        }
                        if (waiter) {
                            resume(ioWeak, std::move(waiter));
                        }
                    });
                }

                // The initiation runs once this coroutine is suspended, so the handler
                // can be resumed from another thread as soon as it is stored.
                co_await boost::asio::async_initiate<decltype(boost::asio::use_awaitable), void()>(
                    [&callState, ex = io_ptr_->get_executor()](auto handler) {
                        boost::asio::any_completion_handler<void()> waiter(std::move(handler));
                        {
                            std::lock_guard lock(callState->mutex);
                            if (!callState->finished.load(std::memory_order_relaxed)) {
                                callState->waiter = std::move(waiter);
                                return;
                            }
                        }
                        // Finished between the check above and now.
                        boost::asio::post(ex, std::move(waiter));
                    },
                    boost::asio::use_awaitable);

                if (timer) {
                    timer->cancel();
                }
            }

            uint32_t retCode = 0;
            std::shared_ptr<ibmw::util::BufferArrayView> rspBuf;
            {
                std::lock_guard lock(callState->mutex);
                retCode = callState->ret_code;
                rspBuf = std::move(callState->rsp_buf);
            }

            const size_t rspSize = retCode == 0 ? rspBuf->BufferSize() : 0;
            if (rspSize > grpc::kMaxGrpcMessageLength) [[unlikely]] {
                MW_WARN("Response is too long for a grpc message, size: {}", rspSize);
                retCode = IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED;
            }

            // A failed call (also a timeout) still ends the stream, with a gRPC
            // error status and no message, so the client neither waits for its own
            // timeout nor keeps the stream open.
            if (retCode != 0) [[unlikely]] {
                MW_WARN("Handle rpc failed, ret_code: {}", retCode);
                rsp->AddTrailer("grpc-status", grpc::ToGrpcStatus(retCode));
                rsp->AddTrailer("grpc-message", "ibmw rpc status " + std::to_string(retCode));
                co_return;
            }

            // Fill the response data
            auto prefix = grpc::EncodeGrpcMessagePrefix(
                grpc::GrpcMessagePrefix{.compression_flag = 0, .message_length = static_cast<uint32_t>(rspSize)});
            rsp->Write(prefix);
            for (size_t i = 0; i < rspBuf->Size(); ++i) {
                auto bufferView = rspBuf->Data()[i];
                rsp->Write(reinterpret_cast<const uint8_t*>(bufferView.data), bufferView.len);
            }
            rsp->AddTrailer("grpc-status", "0");

            co_return;
        }; // http_handle

        http2_svr_ptr_->RegisterHttpHandleFunc(pattern, std::move(httpHandle));
        MW_INFO("Register http2 handle for service, uri: {}", pattern);

        const auto& discoveryInfo = serviceFuncWrapper.info;
        discovery_catalog_->Add(discoveryInfo.func_name, discoveryInfo.req_type_support_ref.TypeName(),
                                discoveryInfo.rsp_type_support_ref.TypeName());

        return true;
    } catch (std::exception& e) {
        MW_ERROR("Register service func failed, exception: {}", e.what());
        return false;
    }
}

bool GrpcRpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    if (state_.load() != State::kInit) {
        MW_ERROR("Client func can only be registered when state is 'Init'.");
        return false;
    }

    // Basically, we need to find the server url for each client function.
    const auto& info = clientFuncWrapper.info;

    auto findClientOption = std::ranges::find_if(
        options_.clients_options, [funcName = info.func_name](const Options::ClientOptions& clientOption) {
            try {
                auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                return std::regex_match(funcName.begin(), funcName.end(),
                                        std::regex(clientOption.func_name, std::regex::ECMAScript)) ||
                       std::regex_match(realFuncName.begin(), realFuncName.end(),
                                        std::regex(clientOption.func_name, std::regex::ECMAScript));
            } catch (const std::exception& e) {
                MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}", clientOption.func_name,
                        funcName, e.what());
                return false;
            }
        });

    if (findClientOption == options_.clients_options.end()) {
        MW_WARN("Server url is not set for func: {}", info.func_name);
    } else {
        // /ibmw.protocols.example.ExampleService/GetBarData -> 127.0.0.1:8080
        client_server_url_map_.emplace(std::string(rpc::GetFuncNameWithoutPrefix(info.func_name)),
                                       findClientOption->server_url);
    }

    return true;
}

void GrpcRpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        const auto& info = clientCallWrapperPtr->info;
        auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(info.func_name));

        // check ctx, to_addr priority: ctx > server_url
        auto toAddr = clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_TO_ADDR);
        if (toAddr.empty()) {
            auto findItr = client_server_url_map_.find(realFuncName);
            if (findItr != client_server_url_map_.end()) {
                toAddr = findItr->second;
            } else {
                MW_WARN("Server url is not set for func: {}", info.func_name);
                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_ADDR));
                return;
            }
        }

        auto url = util::ParseUrl<std::string>(toAddr);
        if (!url) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_ADDR));
            return;
        }
        if (url->path.empty()) {
            url->path = std::string(rpc::GetFuncNameWithoutPrefix(info.func_name));
        }
        MW_TRACE("Http2 cli session send request, remote addr {}, path: {}", url->host, url->path);

        asio::co_spawn(
            *io_ptr_,
            [http2CliPoolPtr = http2_cli_pool_ptr_, ioPtr = io_ptr_, clientCallWrapperPtr,
             url]() -> asio::awaitable<void> {
                bool completionDelivered = false;
                auto deliverCompletion = [&completionDelivered, ioPtr, clientCallWrapperPtr](ibmw::rpc::Status status) {
                    if (completionDelivered) [[unlikely]] {
                        MW_ERROR("Grpc client completion already delivered for func: {}",
                                 clientCallWrapperPtr->info.func_name);
                        return;
                    }
                    completionDelivered = true;
                    asio::post(*ioPtr, [clientCallWrapperPtr, status = std::move(status)]() mutable {
                        CallResultCallback(*clientCallWrapperPtr, status);
                    });
                };

                try {
                    client::ClientOptions cliOptions{.host = std::string(url->host),
                                                     .service = std::string(url->service),
                                                     .http2_settings = http2::Session::Http2Settings{
                                                         .max_concurrent_streams = 100,
                                                         .initial_window_size = (1U << 31) - 1,
                                                     }};

                    auto clientPtr = co_await http2CliPoolPtr->GetClient(cliOptions);
                    if (!clientPtr) [[unlikely]] {
                        MW_WARN("Can not get http client!");
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                        co_return;
                    }

                    auto reqPtr = std::make_shared<http2::Request>();
                    reqPtr->SetUrl(*url);
                    reqPtr->SetMethod("POST");
                    reqPtr->AddHeader("te", "trailers");
                    reqPtr->AddHeader("user-agent", std::string("grpc-c++-ibmw/") + GetIbmwVersion());

                    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
                    if (timeout <= chrono::nanoseconds(0)) [[unlikely]] {
                        timeout = chrono::nanoseconds::max();
                    }
                    reqPtr->AddHeader("grpc-timeout", grpc::FormatTimeout(timeout));

                    auto [metaKeyValsArray, metaKeyValsArrayLen] = clientCallWrapperPtr->ctx_ref.GetMetaKeyValsArray();
                    for (size_t ii = 0; ii + 1 < metaKeyValsArrayLen; ii += META_KEY_VALUE_STRIDE) {
                        auto key = ibmw::util::ToStdStringView(metaKeyValsArray[ii]);
                        auto val = ibmw::util::ToStdStringView(metaKeyValsArray[ii + 1]);
                        reqPtr->AddHeader(key, val);
                    }

                    std::string serializationType(clientCallWrapperPtr->ctx_ref.GetSerializationType());

                    static const std::unordered_map<std::string_view, std::string_view>
                        kSerializationTypeToContentTypeMap = {{"json", "application/grpc+json"},
                                                              {"cdr", "application/grpc+proto"},
                                                              {"ros2", "application/grpc+ros2"}};

                    auto findItr = kSerializationTypeToContentTypeMap.find(serializationType);
                    if (findItr == kSerializationTypeToContentTypeMap.end()) {
                        MW_ERROR("Unsupported serialization type: {}", serializationType);
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_SERIALIZATION_TYPE));
                        co_return;
                    }
                    reqPtr->AddHeader("content-type", findItr->second);

                    auto bufferArrayViewPtr = ibmw::runtime::core::service::TrySerializeReqWithCache(
                        *clientCallWrapperPtr, serializationType);
                    if (!bufferArrayViewPtr) [[unlikely]] {
                        MW_WARN("Serialize request failed.");
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
                        co_return;
                    }

                    const size_t reqSize = bufferArrayViewPtr->BufferSize();
                    if (reqSize > grpc::kMaxGrpcMessageLength) [[unlikely]] {
                        MW_WARN("Request is too long for a grpc message, size: {}", reqSize);
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
                        co_return;
                    }

                    auto prefix = grpc::EncodeGrpcMessagePrefix(grpc::GrpcMessagePrefix{
                        .compression_flag = 0, .message_length = static_cast<uint32_t>(reqSize)});
                    reqPtr->Write(prefix);

                    for (size_t i = 0; i < bufferArrayViewPtr->Size(); ++i) {
                        auto bufferArrayView = bufferArrayViewPtr->Data()[i];
                        reqPtr->Write(reinterpret_cast<const uint8_t*>(bufferArrayView.data), bufferArrayView.len);
                    }

                    auto rspPtr = co_await clientPtr->HttpSendRecvCo(reqPtr, timeout);

                    // Check the grpc status
                    auto trailers = rspPtr->GetTrailers();
                    auto grpcStatusItr = trailers.find("grpc-status");
                    if (grpcStatusItr == trailers.end() || grpcStatusItr->second != "0") {
                        MW_WARN("Grpc status is not set or non-zero for response.");
                        for (const auto& [key, value] : trailers) {
                            MW_WARN("Trailer: {} = {}", key, value);
                        }
                        deliverCompletion(ibmw::rpc::Status(grpcStatusItr == trailers.end()
                                                                ? static_cast<uint32_t>(IBMW_RPC_STATUS_CLI_UNKNOWN)
                                                                : grpc::FromGrpcStatus(grpcStatusItr->second)));
                        co_return;
                    }

                    // Check the grpc message prefix
                    auto bodyStrView = rspPtr->GetBody().GetStringView();
                    std::optional<grpc::GrpcMessagePrefix> rspPrefix = grpc::ParseGrpcMessagePrefix(bodyStrView);
                    if (!rspPrefix) [[unlikely]] {
                        MW_WARN("Http2 response body is not a valid grpc message, body_len: {}", bodyStrView.size());
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                        co_return;
                    }
                    if (rspPrefix->compression_flag != 0) {
                        MW_WARN("Not support grpc compression now");
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                        co_return;
                    }
                    if (bodyStrView.size() != grpc::kGrpcMessagePrefixSize + rspPrefix->message_length) [[unlikely]] {
                        MW_WARN(
                            "Http2 response body size not equal to grpc message length, body_len: {}, message_len: {}",
                            bodyStrView.size(), rspPrefix->message_length);
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                        co_return;
                    }

                    // Skip the grpc compression flag and length prefix
                    bodyStrView.remove_prefix(grpc::kGrpcMessagePrefixSize);

                    // Deserialize the response
                    std::vector<ibmw_buffer_view_t> bufferViewVec;
                    bufferViewVec.push_back({.data = bodyStrView.data(), .len = bodyStrView.size()});
                    auto bufferArrayView =
                        ibmw_buffer_array_view_t{.data = bufferViewVec.data(), .len = bufferViewVec.size()};
                    auto tempRsp = clientCallWrapperPtr->info.rsp_type_support_ref.CreateSharedPtr();
                    auto deserializeRet = clientCallWrapperPtr->info.rsp_type_support_ref.Deserialize(
                        serializationType, bufferArrayView, tempRsp.get());
                    if (!deserializeRet) [[unlikely]] {
                        MW_WARN("Deserialize response failed.");
                        deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
                        co_return;
                    }

                    clientCallWrapperPtr->info.rsp_type_support_ref.Copy(tempRsp.get(), clientCallWrapperPtr->rsp_ptr);

                    deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
                    co_return;
                } catch (std::exception& e) {
                    MW_ERROR("Invoke failed, exception: {}", e.what());
                    deliverCompletion(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                    co_return;
                }
            },
            boost::asio::detached);
    } catch (std::exception& e) {
        MW_ERROR("Invoke failed, exception: {}", e.what());
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
    }
}

} // namespace ibmw::extensions::grpc_extension
