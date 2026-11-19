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

#include "net_ext/http/http_rpc_driver.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <mutex>
#include <optional>
#include <regex>

#include <boost/asio/any_completion_handler.hpp>

#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "cpp/util/buffer.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver_tools.h"
#include "net_ext/global.h"
#include "base/url_encode.h"
#include "net_base/http_media_type.h"
#include "net_ext/meta_filter.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::net_extension::HttpRpcDriver::Options> {
    using Options = ibmw::extensions::net_extension::HttpRpcDriver::Options;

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

        for (const auto& origin : rhs.cors_allow_origins) {
            node["cors_allow_origins"].push_back(origin);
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

        if (const auto origins = node["cors_allow_origins"]; origins && origins.IsSequence()) {
            for (const auto& originNode : origins) {
                rhs.cors_allow_origins.emplace_back(originNode.as<std::string>());
            }
        } else if (origins && origins.IsScalar()) { // a single origin (or "*")
            rhs.cors_allow_origins.emplace_back(origins.as<std::string>());
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::net_extension {

namespace {
// The context meta array stores key and value next to each other.
constexpr size_t META_ARRAY_ITEMS_PER_PAIR = 2;
// Used when the caller did not set a positive rpc timeout.
constexpr std::chrono::seconds DEFAULT_RPC_TIMEOUT{5};
} // namespace

void HttpRpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Http Service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
    if (http_svr_ptr_) {
        namespace http = boost::beast::http;
        using Server = ibmw::common::net::AsioHttpServer;
        http_svr_ptr_->RegisterHttpHandleFunc<http::string_body>(
            ibmw::discovery::service_protocol::kHttpPath,
            [catalog = discovery_catalog_](
                const http::request<http::dynamic_body>& req, http::response<http::string_body>& rsp,
                std::chrono::nanoseconds) -> boost::asio::awaitable<Server::HttpHandleStatus> {
                rsp.result(req.method() == http::verb::get ? http::status::ok : http::status::method_not_allowed);
                rsp.set(http::field::content_type, "application/json");
                rsp.set(http::field::cache_control, "no-store");
                rsp.body() = req.method() == http::verb::get ? catalog->Encode() : "{}";
                rsp.keep_alive(req.keep_alive());
                rsp.prepare_payload();
                co_return Server::HttpHandleStatus::kOk;
            });
    }
}

void HttpRpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
}

void HttpRpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    if (http_svr_ptr_) {
        http_svr_ptr_->Shutdown();
    }
    http_cli_pool_ptr_->Shutdown();
}

bool HttpRpcDriver::SetCorsAllowOrigin(const boost::beast::http::request<boost::beast::http::dynamic_body>& req,
                                       boost::beast::http::response<boost::beast::http::dynamic_body>& rsp) const
{
    namespace http = boost::beast::http;
    if (options_.cors_allow_origins.empty()) {
        return false;
    }

    const bool anyOrigin = std::find(options_.cors_allow_origins.begin(), options_.cors_allow_origins.end(), "*") !=
                           options_.cors_allow_origins.end();
    // The answer depends on the origin, also when it is rejected or missing (caches).
    if (!anyOrigin) {
        rsp.set(http::field::vary, "Origin");
    }

    auto originItr = req.find(http::field::origin);
    if (originItr == req.end()) {
        return false;
    }
    std::string_view origin(originItr->value().data(), originItr->value().size());

    if (anyOrigin) {
        rsp.set(http::field::access_control_allow_origin, "*");
        return true;
    }
    for (const auto& allowed : options_.cors_allow_origins) {
        if (allowed == origin) {
            rsp.set(http::field::access_control_allow_origin, originItr->value());
            return true;
        }
    }
    return false;
}

bool HttpRpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        if (!http_svr_ptr_) {
            MW_ERROR("Failed to register service function: please set http listen IP and port in the configuration.");
            return false;
        }

        namespace asio = boost::asio;
        namespace http = boost::beast::http;
        namespace util = ibmw::common::util;

        std::string pattern =
            std::string("/rpc") + std::string(rpc::GetFuncNameWithoutPrefix(serviceFuncWrapper.info.func_name));

        ibmw::common::net::AsioHttpServer::HttpHandle<http::dynamic_body> httpHandle =
            [this, &serviceFuncWrapper](const http::request<http::dynamic_body>& req,
                                        http::response<http::dynamic_body>& rsp, std::chrono::nanoseconds timeout)
            -> asio::awaitable<ibmw::common::net::AsioHttpServer::HttpHandleStatus> {
            // Create a service invoke wrapper
            auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
                runtime::core::service::ServiceMessageFrame{.info = serviceFuncWrapper.info});
            const auto& info = serviceInvokeWrapperPtr->info;

            // Create service ctx
            auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
            serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

            // Serialization type
            std::string serializationType;

            // CORS only for configured origins
            const bool corsAllowed = SetCorsAllowOrigin(req, rsp);

            // if is a options request
            if (req.method() == http::verb::options) {
                if (corsAllowed) {
                    rsp.set(http::field::access_control_allow_methods, "POST, OPTIONS");
                    rsp.set(http::field::access_control_allow_headers, "Content-Type, Authorization, X-Requested-With");
                    rsp.set(http::field::access_control_max_age, "86400");
                }

                rsp.result(http::status::ok);
                rsp.keep_alive(req.keep_alive());
                rsp.prepare_payload();
                co_return ibmw::common::net::AsioHttpServer::HttpHandleStatus::kOk;
            }

            // Keeps the CORS headers already set on rsp.
            auto replyError = [&req, &rsp](uint32_t code, std::string_view msg) {
                rsp.result(http::status::internal_server_error);
                rsp.set(kRpcStatusHeader, std::to_string(code));
                rsp.set(http::field::content_type, "text/html");
                boost::beast::ostream(rsp.body()) << "An error occurred: '" << msg << "'";
                rsp.keep_alive(req.keep_alive());
                rsp.prepare_payload();
                return ibmw::common::net::AsioHttpServer::HttpHandleStatus::kOk;
            };

            auto reqContentTypeItr = req.find(http::field::content_type);
            if (reqContentTypeItr == req.end()) [[unlikely]] {
                MW_WARN_INTERVAL(5000, "Http req has no content type, func: {}.", info.func_name);
                co_return replyError(IBMW_RPC_STATUS_SVR_INVALID_DESERIALIZATION_TYPE, "Http req has no content type.");
            }

            auto reqContentTypeBoostSw = reqContentTypeItr->value();
            std::string_view reqContentType(reqContentTypeBoostSw.data(), reqContentTypeBoostSw.size());
            if (ibmw::common::net::HttpMediaTypeIs(reqContentType, "application/json")) {
                serializationType = "json";
                rsp.set(http::field::content_type, "application/json");
            } else if (ibmw::common::net::HttpMediaTypeIs(reqContentType, "application/cdr")) {
                serializationType = "cdr";
                rsp.set(http::field::content_type, "application/cdr");
            } else if (ibmw::common::net::HttpMediaTypeIs(reqContentType, "application/ros2")) {
                serializationType = "ros2";
                rsp.set(http::field::content_type, "application/ros2");
            } else {
                MW_WARN_INTERVAL(5000, "Http req has invalid content type {}, func: {}.", reqContentType,
                                 info.func_name);
                co_return replyError(IBMW_RPC_STATUS_SVR_INVALID_DESERIALIZATION_TYPE,
                                     "Http req has invalid content type.");
            }

            // Read other fields from http header into context; framework fields are
            // set afterwards so a peer cannot override them.
            for (auto const& field : req) {
                auto key =
                    ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.name_string()));
                if (!IsPeerMetaKeyAllowed(key)) {
                    continue;
                }
                ctxPtr->SetMetaValue(
                    key, ibmw::common::util::HttpHeaderDecode(ibmw::common::net::ToStdStringView(field.value())));
            }

            ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE, serializationType);
            ctxPtr->SetFunctionName(info.func_name);
            ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, Name());

            ctxPtr->SetTimeout(timeout);

            // service req deserialization
            const auto& reqBeastBuf = req.body().data();
            std::vector<ibmw_buffer_view_t> bufferViewVec;

            for (auto const buf : boost::beast::buffers_range_ref(reqBeastBuf)) {
                bufferViewVec.emplace_back(
                    ibmw_buffer_view_t{.data = const_cast<void*>(buf.data()), .len = buf.size()});
            }

            ibmw_buffer_array_view_t bufferArrayView{.data = bufferViewVec.data(), .len = bufferViewVec.size()};

            std::shared_ptr<void> serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();
            serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

            bool deserializeRet =
                info.req_type_support_ref.Deserialize(serializationType, bufferArrayView, serviceReqPtr.get());

            if (!deserializeRet) [[unlikely]] {
                MW_WARN_INTERVAL(5000, "Http req deserialize failed, func: {}.", info.func_name);
                co_return replyError(IBMW_RPC_STATUS_SVR_DESERIALIZATION_FAILED, "Http req deserialize failed.");
            }

            // Create service rsp
            std::shared_ptr<void> serviceRspPtr = info.rsp_type_support_ref.CreateSharedPtr();
            serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

            // The callback may run on any thread, before or after this coroutine
            // suspends, and after it gave up. All hand-over goes through CallState
            // under its mutex: whoever finishes the call first (answer or timeout)
            // takes the suspended coroutine's handler and resumes it. Nothing but
            // this coroutine touches the timer.
            struct CallState {
                std::mutex mutex;
                std::atomic<bool> finished{false}; // written under mutex; also read as a hint
                uint32_t ret_code = 0;
                std::shared_ptr<ibmw::util::BufferArrayView> rsp_buf;
                asio::any_completion_handler<void()> waiter;
            };
            auto callState = std::make_shared<CallState>();

            const auto deadline =
                timeout >= std::chrono::steady_clock::time_point::max() - std::chrono::steady_clock::now()
                    ? std::chrono::steady_clock::time_point::max()
                    : std::chrono::steady_clock::now() + timeout;

            // Resumes the coroutine on its io_context. If that is already gone the
            // coroutine frame is leaked: destroying it here would touch dead services.
            auto resume = [](const std::weak_ptr<asio::io_context>& ioWeak,
                             asio::any_completion_handler<void()> waiter) {
                if (auto io = ioWeak.lock()) {
                    asio::post(io->get_executor(), std::move(waiter));
                } else {
                    new asio::any_completion_handler<void()>(std::move(waiter));
                }
            };

            serviceInvokeWrapperPtr->callback = [serviceInvokeWrapperPtr, ctxPtr, serviceReqPtr, serviceRspPtr,
                                                 serializationType{std::move(serializationType)},
                                                 ioWeak = std::weak_ptr<asio::io_context>(io_ptr_), resume,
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
                    // service rsp serialization
                    rspBuf = ibmw::runtime::core::service::TrySerializeRspWithCache(*serviceInvokeWrapperPtr,
                                                                                    serializationType);
                    if (!rspBuf) [[unlikely]] {
                        retCode = IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED;
                    }
                }

                asio::any_completion_handler<void()> waiter;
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
            };

            // Call service rpc
            serviceFuncWrapper.service_func(serviceInvokeWrapperPtr);

            // A synchronous answer (the common case) needs no wait at all.
            if (!callState->finished.load(std::memory_order_acquire)) {
                std::optional<asio::steady_timer> timer;
                if (deadline != std::chrono::steady_clock::time_point::max()) {
                    timer.emplace(*io_ptr_, deadline);
                    timer->async_wait([callState, ioWeak = std::weak_ptr<asio::io_context>(io_ptr_),
                                       resume](const boost::system::error_code& ec) {
                        if (ec) {
                            return; // cancelled: the call finished first
                        }
                        asio::any_completion_handler<void()> waiter;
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
                co_await asio::async_initiate<decltype(asio::use_awaitable), void()>(
                    [&callState, ex = io_ptr_->get_executor()](auto handler) {
                        asio::any_completion_handler<void()> waiter(std::move(handler));
                        {
                            std::lock_guard lock(callState->mutex);
                            if (!callState->finished.load(std::memory_order_relaxed)) {
                                callState->waiter = std::move(waiter);
                                return;
                            }
                        }
                        // Finished between the check above and now.
                        asio::post(ex, std::move(waiter));
                    },
                    asio::use_awaitable);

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

            if (retCode != 0) [[unlikely]] {
                co_return replyError(retCode, "Handle rpc failed, code: " + std::to_string(retCode) + ".");
            }

            // Fill http rsp package and copy it directly
            size_t rspSize = rspBuf->BufferSize();
            auto rspBeastBuf = rsp.body().prepare(rspSize);

            const auto* data = rspBuf->Data();
            size_t bufferArrayPos = 0;
            size_t bufferPos = 0;

            for (auto buf : boost::beast::buffers_range_ref(rspBeastBuf)) {
                size_t curBeastBufPos = 0;
                while (curBeastBufPos < buf.size()) {
                    size_t curBeastBufferSize = buf.size() - curBeastBufPos;
                    size_t curBufferSize = data[bufferArrayPos].len - bufferPos;

                    size_t curCopySize = std::min(curBeastBufferSize, curBufferSize);

                    std::copy_n(static_cast<const char*>(data[bufferArrayPos].data) + bufferPos, curCopySize,
                                static_cast<char*>(buf.data()) + curBeastBufPos);

                    bufferPos += curCopySize;
                    if (bufferPos == data[bufferArrayPos].len) {
                        ++bufferArrayPos;
                        bufferPos = 0;
                    }

                    curBeastBufPos += curCopySize;
                }
            }
            rsp.body().commit(rspSize);

            rsp.keep_alive(req.keep_alive());
            rsp.prepare_payload();

            co_return ibmw::common::net::AsioHttpServer::HttpHandleStatus::kOk;
        };

        http_svr_ptr_->RegisterHttpHandleFunc<http::dynamic_body>(pattern, std::move(httpHandle));
        MW_INFO("Register http handle for service, uri '{}'", pattern);

        const auto& info = serviceFuncWrapper.info;
        discovery_catalog_->Add(info.func_name, info.req_type_support_ref.TypeName(),
                                info.rsp_type_support_ref.TypeName());

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool HttpRpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = clientFuncWrapper.info;

        auto findClientOption =
            std::find_if(options_.clients_options.begin(), options_.clients_options.end(),
                         [funcName = info.func_name](const Options::ClientOptions& clientOption) {
                             try {
                                 auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                                 return std::regex_match(funcName.begin(), funcName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(realFuncName.begin(), realFuncName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         clientOption.func_name, funcName, e.what());
                                 return false;
                             }
                         });

        if (findClientOption == options_.clients_options.end()) {
            MW_WARN("Server url is not set for func: {}", info.func_name);
        } else {
            client_server_url_map_.emplace(rpc::GetFuncNameWithoutPrefix(info.func_name), findClientOption->server_url);
        }

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

uint32_t HttpRpcDriver::RpcStatusFromHttp(unsigned httpStatus, std::string_view rpcStatusHeader) noexcept
{
    uint32_t code = 0;
    const char* end = rpcStatusHeader.data() + rpcStatusHeader.size();
    const auto [ptr, ec] = std::from_chars(rpcStatusHeader.data(), end, code);
    if (ec == std::errc() && ptr == end && code != IBMW_RPC_STATUS_OK) {
        return code;
    }

    switch (httpStatus) {
        case 404:
            return IBMW_RPC_STATUS_SVR_NOT_FOUND;
        case 408:
        case 504:
            return IBMW_RPC_STATUS_TIMEOUT;
        case 500:
            return IBMW_RPC_STATUS_SVR_HANDLE_FAILED;
        case 501:
            return IBMW_RPC_STATUS_SVR_NOT_IMPLEMENTED;
        case 503:
            return IBMW_RPC_STATUS_SVR_NOT_READY;
        default:
            return IBMW_RPC_STATUS_SVR_UNKNOWN;
    }
}

void HttpRpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        namespace asio = boost::asio;
        namespace http = boost::beast::http;
        namespace util = ibmw::common::util;

        const auto& info = clientCallWrapperPtr->info;

        auto realFuncName = rpc::GetFuncNameWithoutPrefix(info.func_name);

        // Check ctx, priority of to_addr: ctx > server_url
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

        // The views point into the call's context meta or into options_, both of
        // which outlive the call (the coroutine reads ctx_ref as well).
        auto url = util::ParseUrl<std::string_view>(toAddr);
        if (!url) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_ADDR));
            return;
        }

        asio::co_spawn(
            *io_ptr_,
            [httpCliPoolPtr{http_cli_pool_ptr_}, clientCallWrapperPtr, url]() -> asio::awaitable<void> {
                const auto& info = clientCallWrapperPtr->info;

                std::string urlPath(url->path);
                if (urlPath.empty()) {
                    urlPath = "/rpc" + std::string(rpc::GetFuncNameWithoutPrefix(info.func_name));
                }

                try {
                    ibmw::common::net::AsioHttpClient::Options cliOptions{.host = std::string(url->host),
                                                                          .service = std::string(url->service)};

                    auto clientPtr = co_await httpCliPoolPtr->GetClient(cliOptions);
                    if (!clientPtr) [[unlikely]] {
                        MW_WARN("Can not get http client!");
                        CallResultCallback(*clientCallWrapperPtr,
                                           ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
                        co_return;
                    }

                    http::request<http::dynamic_body> req{http::verb::post, urlPath, 11};
                    req.set(http::field::host, ibmw::common::net::ToBeastStringView(url->host));
                    req.set(http::field::user_agent, "ibmw");

                    auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
                    if (timeout <= std::chrono::nanoseconds(0)) {
                        timeout = DEFAULT_RPC_TIMEOUT;
                    }
                    // Rounded up: the header has whole seconds and the server must not
                    // give up before the client does.
                    req.set(http::field::timeout,
                            std::to_string(std::chrono::ceil<std::chrono::seconds>(timeout).count()));

                    std::string serializationType(
                        clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE));
                    if (serializationType == "json") {
                        req.set(http::field::content_type, "application/json");
                    } else if (serializationType == "cdr") {
                        req.set(http::field::content_type, "application/cdr");
                    } else if (serializationType == "ros2") {
                        req.set(http::field::content_type, "application/ros2");
                    } else {
                        CallResultCallback(*clientCallWrapperPtr,
                                           ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_SERIALIZATION_TYPE));
                        co_return;
                    }

                    // Set other context meta fields to http header
                    auto [metaKeyValsArray, metaKeyValsArrayLen] = clientCallWrapperPtr->ctx_ref.GetMetaKeyValsArray();
                    for (size_t ii = 0; ii + 1 < metaKeyValsArrayLen; ii += META_ARRAY_ITEMS_PER_PAIR) {
                        auto key = ibmw::util::ToStdStringView(metaKeyValsArray[ii]);
                        auto val = ibmw::util::ToStdStringView(metaKeyValsArray[ii + 1]);
                        req.set(ibmw::common::util::HttpHeaderEncode(key), ibmw::common::util::HttpHeaderEncode(val));
                    }

                    // client req serialization
                    auto bufferArrayViewPtr = ibmw::runtime::core::service::TrySerializeReqWithCache(
                        *clientCallWrapperPtr, serializationType);
                    if (!bufferArrayViewPtr) [[unlikely]] {
                        // Serialization failed
                        CallResultCallback(*clientCallWrapperPtr,
                                           ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
                        co_return;
                    }

                    // Fill the http req package and copy it directly
                    size_t reqSize = bufferArrayViewPtr->BufferSize();
                    auto reqBeastBuf = req.body().prepare(reqSize);

                    const auto* data = bufferArrayViewPtr->Data();
                    auto bufferArrayPos = 0;
                    size_t bufferPos = 0;

                    for (auto buf : boost::beast::buffers_range_ref(reqBeastBuf)) {
                        size_t curBeastBufPos = 0;
                        while (curBeastBufPos < buf.size()) {
                            size_t curBeastBufferSize = buf.size() - curBeastBufPos;
                            size_t curBufferSize = data[bufferArrayPos].len - bufferPos;

                            size_t curCopySize = std::min(curBeastBufferSize, curBufferSize);

                            std::copy_n(static_cast<const char*>(data[bufferArrayPos].data) + bufferPos, curCopySize,
                                        static_cast<char*>(buf.data()) + curBeastBufPos);

                            bufferPos += curCopySize;
                            if (bufferPos == data[bufferArrayPos].len) {
                                ++bufferArrayPos;
                                bufferPos = 0;
                            }

                            curBeastBufPos += curCopySize;
                        }
                    }
                    req.body().commit(reqSize);

                    req.prepare_payload();
                    req.keep_alive(true);

                    auto rsp = co_await clientPtr->HttpSendRecvCo<http::dynamic_body, http::dynamic_body>(req, timeout);

                    if (rsp.result() != http::status::ok) [[unlikely]] {
                        const auto statusItr = rsp.find(kRpcStatusHeader);
                        CallResultCallback(
                            *clientCallWrapperPtr,
                            ibmw::rpc::Status(RpcStatusFromHttp(
                                rsp.result_int(), statusItr == rsp.end()
                                                      ? std::string_view{}
                                                      : ibmw::common::net::ToStdStringView(statusItr->value()))));
                        co_return;
                    }

                    // client rsp deserialization
                    const auto& rspBeastBuf = rsp.body().data();
                    std::vector<ibmw_buffer_view_t> bufferViewVec;

                    for (auto const buf : boost::beast::buffers_range_ref(rspBeastBuf)) {
                        bufferViewVec.emplace_back(ibmw_buffer_view_t{.data = buf.data(), .len = buf.size()});
                    }

                    ibmw_buffer_array_view_t bufferArrayView{.data = bufferViewVec.data(), .len = bufferViewVec.size()};

                    bool deserializeRet = info.rsp_type_support_ref.Deserialize(serializationType, bufferArrayView,
                                                                                clientCallWrapperPtr->rsp_ptr);

                    if (!deserializeRet) {
                        // Deserialization failed
                        CallResultCallback(*clientCallWrapperPtr,
                                           ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
                        co_return;
                    }

                    CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));

                    co_return;
                } catch (const std::exception& e) {
                    MW_WARN("Http call get exception, info: {}", e.what());
                }

                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
                co_return;
            },
            asio::detached);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

} // namespace ibmw::extensions::net_extension
