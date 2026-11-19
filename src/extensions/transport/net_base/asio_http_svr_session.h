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

#pragma once

// Connection session of AsioHttpServer. Only included by net_base/asio_http_svr.h,
// after the declaration of AsioHttpServer.

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include "net_base/beast_compat.h"
#include "base/log_util.h"
#include "base/string_util.h"
#include "base/url_parser.h"

namespace ibmw::common::net {

class AsioHttpServer::Session : public std::enable_shared_from_this<AsioHttpServer::Session> {
public:
    using Dispatcher = SessionDispatcher;

    Session(const std::shared_ptr<IOCtx>& ioPtr, const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr,
            const std::shared_ptr<Dispatcher>& httpDispatcherPtr)
        : io_ptr_(ioPtr),
          session_socket_strand_(boost::asio::make_strand(*ioPtr)),
          stream_(session_socket_strand_),
          session_mgr_strand_(boost::asio::make_strand(*ioPtr)),
          timer_(session_mgr_strand_), // used only on the mgr strand (TRANS-025)
          logger_ptr_(loggerPtr),
          http_dispatcher_ptr_(httpDispatcherPtr)
    {}

    ~Session() = default;

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void Initialize(const std::shared_ptr<const SessionOptions>& sessionOptionsPtr)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, SessionState::kInit) == SessionState::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        session_options_ptr_ = sessionOptionsPtr;
    }

    void Start()
    {
        MW_REQUIRE(std::atomic_exchange(&state_, SessionState::kStart) == SessionState::kInit,
                   "Method can only be called when state is 'Init'.");

        remote_addr_ = ibmw::common::util::SSToString(stream_.socket().remote_endpoint());

        auto self = this->shared_from_this();

        // Processing co
        boost::asio::co_spawn(session_socket_strand_, ProcessLoop(self), boost::asio::detached);

        // Timer co
        boost::asio::co_spawn(session_mgr_strand_, TimerLoop(self), boost::asio::detached);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, SessionState::kShutdown) == SessionState::kShutdown) {
            return;
        }

        auto self = this->shared_from_this();
        boost::asio::dispatch(session_socket_strand_, [this, self]() { StopSocket(); });
        boost::asio::dispatch(session_mgr_strand_, [this, self]() { StopTimer(); });
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    Tcp::socket& Socket() { return stream_.socket(); }

    std::string_view RemoteAddr() const { return remote_addr_; }

    bool IsRunning() const { return state_.load() == SessionState::kStart; }

    template <typename RspBodyType = boost::beast::http::string_body>
    static Dispatcher::HttpHandle GenHttpDispatcherHandle(HttpHandle<RspBodyType>&& handle)
    {
        return [handle{std::move(handle)}](const std::shared_ptr<Session>& sessionPtr,
                                           const Request<ReqBodyType>& req) -> Awaitable<void> {
            Response<RspBodyType> handleRsp{boost::beast::http::status::ok, req.version()};
            HttpHandleStatus handleStatus;

            auto handleTimeout = RequestTimeout(req);

            std::string errInfo;
            // An exception text can name internal paths and types: it is logged,
            // the client only gets a generic message.
            bool handlerThrew = false;
            try {
                handleStatus = co_await boost::asio::co_spawn(
                    *(sessionPtr->io_ptr_),
                    [&handle, &req, &handleRsp, &handleTimeout]() -> Awaitable<AsioHttpServer::HttpHandleStatus> {
                        return handle(req, handleRsp, handleTimeout);
                    },
                    boost::asio::use_awaitable);

                if (handleStatus != HttpHandleStatus::kOk) {
                    errInfo = "handle failed, status: " + std::to_string(static_cast<uint8_t>(handleStatus));
                }
            } catch (const std::exception& e) {
                errInfo = e.what();
                handlerThrew = true;
            }

            if (!errInfo.empty()) [[unlikely]] {
                co_await WriteHandleError(sessionPtr, req, handleRsp, errInfo, handlerThrew);
                co_return;
            }

            sessionPtr->close_connect_flag_ = handleRsp.need_eof();

            MW_LOG(sessionPtr->GetLogger(), ibmw::common::util::kLogLevelTrace,
                   "Http svr session custom handle request, remote addr {}, close_connect_flag: {}",
                   sessionPtr->RemoteAddr(), sessionPtr->close_connect_flag_);

            co_await boost::beast::http::async_write(sessionPtr->stream_, handleRsp, boost::asio::use_awaitable);

            MW_LOG(sessionPtr->GetLogger(), ibmw::common::util::kLogLevelTrace,
                   "Http svr session async write to {} suc.", sessionPtr->RemoteAddr());

            co_return;
        };
    }

private:
    // Timeout of a custom handle, read from the request's timeout field (whole seconds).
    static std::chrono::nanoseconds RequestTimeout(const Request<ReqBodyType>& req)
    {
        // seconds::max() would overflow the nanoseconds parameter.
        auto handleTimeout = std::chrono::nanoseconds::max();
        auto reqTimeoutItr = req.find(boost::beast::http::field::timeout);
        if (reqTimeoutItr == req.end()) {
            return handleTimeout;
        }
        auto timeoutStr = ToStdStringView(reqTimeoutItr->value());
        uint64_t timeoutS = 0;
        auto [end, ec] = std::from_chars(timeoutStr.data(), timeoutStr.data() + timeoutStr.size(), timeoutS);
        constexpr uint64_t kMaxTimeoutS =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::nanoseconds::max()).count();
        // 0 means "not set" (and older clients round sub-second timeouts down to 0).
        if (ec == std::errc() && end == timeoutStr.data() + timeoutStr.size() && timeoutS > 0 &&
            timeoutS < kMaxTimeoutS) {
            handleTimeout = std::chrono::seconds(timeoutS);
        }
        return handleTimeout;
    }

    // Answers a failed custom handle with a server error.
    template <typename RspBodyType>
    static Awaitable<void> WriteHandleError(const std::shared_ptr<Session>& sessionPtr, const Request<ReqBodyType>& req,
                                            const Response<RspBodyType>& handleRsp, const std::string& errInfo,
                                            bool handlerThrew)
    {
        auto rsp = ServerErrorHandle(req, handlerThrew ? "internal error" : errInfo);
        // Keep the CORS decision of the handler: a browser can read the error.
        for (const auto field :
             {boost::beast::http::field::access_control_allow_origin, boost::beast::http::field::vary}) {
            if (auto itr = handleRsp.find(field); itr != handleRsp.end()) {
                rsp.set(field, itr->value());
            }
        }
        sessionPtr->close_connect_flag_ = rsp.need_eof();

        MW_LOG(sessionPtr->GetLogger(), ibmw::common::util::kLogLevelWarn,
               "Http svr session custom handle request get exp, error info: {}, remote addr {}, "
               "close_connect_flag: {}",
               errInfo, sessionPtr->RemoteAddr(), sessionPtr->close_connect_flag_);

        co_await boost::beast::http::async_write(sessionPtr->stream_, rsp, boost::asio::use_awaitable);
        MW_LOG(sessionPtr->GetLogger(), ibmw::common::util::kLogLevelTrace, "Http svr session async write to {} suc.",
               sessionPtr->RemoteAddr());
    }

    Awaitable<void> ProcessLoop(std::shared_ptr<Session> self)
    {
        try {
            namespace http = boost::beast::http;

            boost::beast::flat_buffer buffer;

            while (state_.load() == SessionState::kStart && !close_connect_flag_) {
                http::request_parser<ReqBodyType> reqParser;
                reqParser.eager(true);
                constexpr uint64_t maxReqBodySize = 1024 * 1024 * 16;
                reqParser.body_limit(maxReqBodySize);
                size_t readDataSize = co_await http::async_read(stream_, buffer, reqParser, boost::asio::use_awaitable);
                MW_TRACE("Http svr session async read {} bytes from {}", readDataSize, RemoteAddr());
                Request<ReqBodyType> req = reqParser.release();
                tick_has_data_ = true;

                co_await HandleRequest(self, req);
            }
        } catch (const std::exception& e) {
            MW_TRACE("Http svr session get exception and exit, remote addr {}, exception info: {}", RemoteAddr(),
                     e.what());
        }

        Shutdown();

        co_return;
    }

    Awaitable<void> HandleRequest(const std::shared_ptr<Session>& self, Request<ReqBodyType>& req)
    {
        // Check bad req
        std::string_view badReqCheckRet = CheckBadRequest(req);
        if (!badReqCheckRet.empty()) {
            const auto& rsp = BadRequestHandle(req, badReqCheckRet);
            close_connect_flag_ = rsp.need_eof();

            MW_WARN(
                "Http svr session get bad request, remote addr {}, err msg: {}, "
                "close_connect_flag: {}",
                RemoteAddr(), badReqCheckRet, close_connect_flag_);
            co_await WriteResponse(rsp);
            co_return;
        }

        // Check url
        auto urlStruct = ibmw::common::util::ParseUrl(ToStdStringView(req.target()));
        if (!urlStruct) {
            const auto& rsp = BadRequestHandle(req, "Can not parse url");
            close_connect_flag_ = rsp.need_eof();

            MW_WARN("Http svr session can not parse url: {}, remote addr {}, close_connect_flag: {}",
                    ToStdStringView(req.target()), RemoteAddr(), close_connect_flag_);
            co_await WriteResponse(rsp);
            co_return;
        }

        // Process handle-class requests
        const auto& handle = http_dispatcher_ptr_->GetHttpHandle(urlStruct->path);
        if (handle) {
            req.set("Remote-Endpoint", ToBeastStringView(RemoteAddr()));
            co_await handle(self, req);
            co_return;
        }

        // Process file-class requests
        co_await HandleFileRequest(req, urlStruct->path);
    }

    Awaitable<void> HandleFileRequest(const Request<ReqBodyType>& req, std::string_view urlPath)
    {
        namespace http = boost::beast::http;

        if (session_options_ptr_->doc_root.empty()) {
            co_await WriteNotFound(req, urlPath);
            co_return;
        }

        std::string path = PathCat(session_options_ptr_->doc_root, urlPath);
        if (urlPath.empty() || urlPath.back() == '/') {
            path.append("index.html");
        }

        boost::beast::error_code ec;
        http::file_body::value_type body;
        body.open(path.c_str(), boost::beast::file_mode::scan, ec);

        if (ec == boost::beast::errc::no_such_file_or_directory) {
            co_await WriteNotFound(req, urlPath);
            co_return;
        }

        if (ec) {
            const auto& rsp = ServerErrorHandle(req, ec.message());
            close_connect_flag_ = rsp.need_eof();

            MW_WARN(
                "Http svr session get server error, err msg: {}, remote addr {}, "
                "close_connect_flag: {}",
                ec.message(), RemoteAddr(), close_connect_flag_);
            co_await WriteResponse(rsp);
            co_return;
        }

        const auto size = body.size();

        // Process head-class requests
        if (req.method() == http::verb::head) {
            co_await WriteHeadResponse(req, path, size);
            co_return;
        }

        // Process file requests
        Response<http::file_body> rsp{std::piecewise_construct, std::make_tuple(std::move(body)),
                                      std::make_tuple(http::status::ok, req.version())};
        rsp.set(http::field::content_type, ToBeastStringView(MimeType(path)));
        rsp.content_length(size);
        rsp.keep_alive(req.keep_alive());

        close_connect_flag_ = rsp.need_eof();

        MW_TRACE("Http svr session get file request, remote addr {}, close_connect_flag: {}", RemoteAddr(),
                 close_connect_flag_);
        co_await WriteResponse(rsp);
    }

    Awaitable<void> WriteNotFound(const Request<ReqBodyType>& req, std::string_view urlPath)
    {
        const auto& rsp = NotFoundHandle(req, urlPath);
        close_connect_flag_ = rsp.need_eof();

        MW_WARN("Http svr session get 404, path: '{}', remote addr {}, close_connect_flag: {}", urlPath, RemoteAddr(),
                close_connect_flag_);
        co_await WriteResponse(rsp);
    }

    Awaitable<void> WriteHeadResponse(const Request<ReqBodyType>& req, const std::string& path, uint64_t size)
    {
        namespace http = boost::beast::http;

        Response<http::empty_body> rsp{http::status::ok, req.version()};
        rsp.set(http::field::content_type, ToBeastStringView(MimeType(path)));
        rsp.content_length(size);
        rsp.keep_alive(req.keep_alive());

        close_connect_flag_ = rsp.need_eof();

        MW_TRACE("Http svr session get head request, remote addr {}, close_connect_flag: {}", RemoteAddr(),
                 close_connect_flag_);
        co_await WriteResponse(rsp);
    }

    template <typename ResponseType>
    Awaitable<void> WriteResponse(ResponseType& rsp)
    {
        size_t writeDataSize = co_await boost::beast::http::async_write(stream_, rsp, boost::asio::use_awaitable);
        MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
    }

    Awaitable<void> TimerLoop([[maybe_unused]] std::shared_ptr<Session> self)
    {
        try {
            while (state_.load() == SessionState::kStart) {
                timer_.expires_after(session_options_ptr_->max_no_data_duration);
                co_await timer_.async_wait(boost::asio::use_awaitable);

                if (tick_has_data_) {
                    tick_has_data_ = false;
                } else {
                    MW_TRACE("Http svr session exit due to timeout({}ms), remote addr {}.",
                             std::chrono::duration_cast<std::chrono::milliseconds>(
                                 session_options_ptr_->max_no_data_duration)
                                 .count(),
                             RemoteAddr());
                    break;
                }
            }
        } catch (const std::exception& e) {
            MW_TRACE("Http svr session timer get exception and exit, remote addr {}, exception info: {}", RemoteAddr(),
                     e.what());
        }

        Shutdown();

        co_return;
    }

    void StopSocket()
    {
        constexpr uint32_t stopStepShutdownSocket = 1;
        constexpr uint32_t stopStepCancelSocket = 2;
        constexpr uint32_t stopStepCloseSocket = 3;
        constexpr uint32_t stopStepCancelStream = 4;
        constexpr uint32_t stopStepCloseStream = 5;
        constexpr uint32_t stopStepReleaseSocket = 6;
        uint32_t stopStep = stopStepShutdownSocket;
        while (stopStep) {
            try {
                switch (stopStep) {
                    case stopStepShutdownSocket:
                        stream_.socket().shutdown(boost::asio::ip::tcp::socket::shutdown_both);
                        ++stopStep;
                    case stopStepCancelSocket:
                        stream_.socket().cancel();
                        ++stopStep;
                    case stopStepCloseSocket:
                        stream_.socket().close();
                        ++stopStep;
                    case stopStepCancelStream:
                        stream_.cancel();
                        ++stopStep;
                    case stopStepCloseStream:
                        stream_.close();
                        ++stopStep;
                    case stopStepReleaseSocket:
                        stream_.release_socket();
                        ++stopStep;
                    default:
                        stopStep = 0;
                        break;
                }
            } catch (const std::exception& e) {
                MW_TRACE("Http svr session stop get exception at step {}, remote addr {}, exception info: {}", stopStep,
                         RemoteAddr(), e.what());
                ++stopStep;
            }
        }
    }

    void StopTimer()
    {
        uint32_t stopStep = 1;
        while (stopStep) {
            try {
                switch (stopStep) {
                    case 1:
                        timer_.cancel();
                        ++stopStep;
                    default:
                        stopStep = 0;
                        break;
                }
            } catch (const std::exception& e) {
                MW_WARN("Http svr session mgr stop get exception at step {}, remote addr {}, exception info: {}",
                        stopStep, RemoteAddr(), e.what());
                ++stopStep;
            }
        }
    }

    static std::string_view MimeType(std::string_view path)
    {
        auto const ext = [&path] {
            auto const pos = path.rfind('.');
            if (pos == std::string_view::npos) {
                return std::string_view();
            }
            return path.substr(pos);
        }();

        struct MimeEntry {
            std::string_view ext;
            std::string_view type;
        };
        static constexpr auto kMimeTable = std::to_array<MimeEntry>({
            {".htm", "text/html"},
            {".html", "text/html"},
            {".php", "text/html"},
            {".css", "text/css"},
            {".txt", "text/plain"},
            {".js", "application/javascript"},
            {".json", "application/json"},
            {".xml", "application/xml"},
            {".swf", "application/x-shockwave-flash"},
            {".flv", "video/x-flv"},
            {".png", "image/png"},
            {".jpe", "image/jpeg"},
            {".jpeg", "image/jpeg"},
            {".jpg", "image/jpeg"},
            {".gif", "image/gif"},
            {".bmp", "image/bmp"},
            {".ico", "image/vnd.microsoft.icon"},
            {".tiff", "image/tiff"},
            {".tif", "image/tiff"},
            {".svg", "image/svg+xml"},
            {".svgz", "image/svg+xml"},
        });

        const auto beastExt = ToBeastStringView(ext);
        for (const auto& entry : kMimeTable) {
            if (boost::beast::iequals(beastExt, ToBeastStringView(entry.ext))) {
                return entry.type;
            }
        }
        return "application/text";
    }

    static std::string PathCat(std::string_view base, std::string_view path)
    {
        if (base.empty()) {
            return std::string(path);
        }
        std::string result(base);
        char constexpr kPathSeparator = '/';
        if (result.back() == kPathSeparator) {
            result.resize(result.size() - 1);
        }
        result.append(path.data(), path.size());
        return result;
    }

    static std::string_view CheckBadRequest(const Request<ReqBodyType>& req)
    {
        namespace http = boost::beast::http;

        // HTTP method check
        if (req.method() != http::verb::get && req.method() != http::verb::head && req.method() != http::verb::post &&
            req.method() != http::verb::options) {
            return "UnSupport HTTP-method";
        }

        // uri check
        const auto target = ToStdStringView(req.target());
        if (target.empty() || target[0] != '/' || target.find("..") != std::string_view::npos) {
            return "Illegal request-target";
        }

        return "";
    }

    static Response<boost::beast::http::string_body> BadRequestHandle(const Request<ReqBodyType>& req,
                                                                      std::string_view info)
    {
        namespace http = boost::beast::http;

        Response<http::string_body> rsp{http::status::bad_request, req.version()};
        rsp.set(http::field::content_type, "text/html");
        rsp.keep_alive(req.keep_alive());
        rsp.body() = info;
        rsp.prepare_payload();
        return rsp;
    }

    static Response<boost::beast::http::string_body> NotFoundHandle(const Request<ReqBodyType>& req,
                                                                    std::string_view info)
    {
        namespace http = boost::beast::http;

        Response<http::string_body> rsp{http::status::not_found, req.version()};
        rsp.set(http::field::content_type, "text/html");
        rsp.keep_alive(req.keep_alive());
        rsp.body() = "The resource '" + std::string(info) + "' was not found.";
        rsp.prepare_payload();
        return rsp;
    }

    static Response<boost::beast::http::string_body> ServerErrorHandle(const Request<ReqBodyType>& req,
                                                                       std::string_view info)
    {
        namespace http = boost::beast::http;

        Response<http::string_body> rsp{http::status::internal_server_error, req.version()};
        rsp.set(http::field::content_type, "text/html");
        rsp.keep_alive(req.keep_alive());
        rsp.body() = "An error occurred: '" + std::string(info) + "'";
        rsp.prepare_payload();
        return rsp;
    }

private:
    enum class SessionState : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    // IO CTX
    std::shared_ptr<IOCtx> io_ptr_;
    Strand session_socket_strand_;
    boost::beast::tcp_stream stream_;
    Strand session_mgr_strand_;
    Timer timer_;

    // Log handle
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    // Dispatcher
    std::shared_ptr<Dispatcher> http_dispatcher_ptr_;

    // Options
    std::shared_ptr<const SessionOptions> session_options_ptr_;

    // State
    std::atomic<SessionState> state_ = SessionState::kPreInit;

    // misc
    std::string remote_addr_;
    std::atomic_bool tick_has_data_ = false;
    bool close_connect_flag_ = false;
};

} // namespace ibmw::common::net
