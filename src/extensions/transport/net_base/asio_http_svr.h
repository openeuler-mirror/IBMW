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

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <utility>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include "net_base/beast_compat.h"
#include "net_base/http_dispatcher.h"
#include "base/log_util.h"
#include "base/string_util.h"
#include "base/url_parser.h"

namespace ibmw::common::net {

class AsioHttpServer : public std::enable_shared_from_this<AsioHttpServer> {
public:
    using IOCtx = boost::asio::io_context;
    using Tcp = boost::asio::ip::tcp;
    using Strand = boost::asio::strand<IOCtx::executor_type>;
    using Timer = boost::asio::steady_timer;

    template <class T>
    using Awaitable = boost::asio::awaitable<T>;

    template <class Body>
    using Request = boost::beast::http::request<Body>;

    template <class Body>
    using Response = boost::beast::http::response<Body>;

    using ReqBodyType = boost::beast::http::dynamic_body;

    enum class HttpHandleStatus : uint8_t {
        kOk = 0,
        kFail,
        kTimeout,
    };

    template <typename RspBodyType>
    using HttpHandle = std::function<Awaitable<HttpHandleStatus>(const Request<ReqBodyType>&, Response<RspBodyType>&,
                                                                 std::chrono::nanoseconds)>;

    struct Options {
        /// Listening address
        Tcp::endpoint ep = Tcp::endpoint{boost::asio::ip::address_v4::loopback(), 50080};

        /// Maximum number of connections
        size_t max_session_num = 1000000;

        /// Managing coroutine timer intervals
        std::chrono::nanoseconds mgr_timer_dt = std::chrono::seconds(5);

        /// Maximum time without data
        std::chrono::nanoseconds max_no_data_duration = std::chrono::seconds(60);

        /// Static web page path, supports relative path, requires index.html to exist in the directory.
        /// If empty, it means static web page function is not supported
        std::string doc_root;

        static constexpr std::chrono::milliseconds MIN_MGR_TIMER_DT{100};
        static constexpr std::chrono::seconds MIN_NO_DATA_DURATION{10};

        static Options Verify(const Options& verifyOptions)
        {
            Options options(verifyOptions);

            if (options.max_session_num < 1) {
                options.max_session_num = 1;
            }

            if (options.max_session_num > Tcp::acceptor::max_listen_connections) {
                options.max_session_num = Tcp::acceptor::max_listen_connections;
            }

            if (options.mgr_timer_dt < MIN_MGR_TIMER_DT) {
                options.mgr_timer_dt = MIN_MGR_TIMER_DT;
            }

            if (options.max_no_data_duration < MIN_NO_DATA_DURATION) {
                options.max_no_data_duration = MIN_NO_DATA_DURATION;
            }

            return options;
        }
    };

    explicit AsioHttpServer(const std::shared_ptr<IOCtx>& ioPtr)
        : io_ptr_(ioPtr),
          mgr_strand_(boost::asio::make_strand(*io_ptr_)),
          acceptor_(mgr_strand_),
          acceptor_timer_(mgr_strand_),
          mgr_timer_(mgr_strand_),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()),
          http_dispatcher_ptr_(std::make_shared<Session::Dispatcher>())
    {}

    ~AsioHttpServer() = default;

    AsioHttpServer(const AsioHttpServer&) = delete;
    AsioHttpServer& operator=(const AsioHttpServer&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = loggerPtr;
    }

    template <typename RspBodyType = boost::beast::http::string_body>
    void RegisterHttpHandleFunc(std::string_view pattern, HttpHandle<RspBodyType>&& handle)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        http_dispatcher_ptr_->RegisterHttpHandle(pattern, Session::GenHttpDispatcherHandle(std::move(handle)));
    }

    void Initialize(const Options& options)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = Options::Verify(options);
        session_options_ptr_ = std::make_shared<SessionOptions>(options_);
    }

    void Start()
    {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        // Bind synchronously (no async operation exists yet) so a failure is
        // reported to the caller instead of being lost in a detached coroutine.
        boost::system::error_code ec;
        acceptor_.open(options_.ep.protocol(), ec);
        if (!ec) {
            acceptor_.set_option(boost::asio::ip::tcp::acceptor::reuse_address(true), ec);
        }
        if (!ec) {
            acceptor_.bind(options_.ep, ec);
        }
        if (!ec) {
            acceptor_.listen(boost::asio::ip::tcp::acceptor::max_listen_connections, ec);
        }
        if (ec) {
            boost::system::error_code ignored;
            acceptor_.close(ignored);
            MW_THROW("Http svr failed to listen on {}: {}.", ibmw::common::util::SSToString(options_.ep), ec.message());
        }

        MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
                   "Method can only be called when state is 'Init'.");

        auto self = this->shared_from_this();
        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                while (state_.load() == State::kStart) {
                    try {
                        // If the number of connections reaches the upper limit, wait for a while before trying
                        if (session_ptr_list_.size() >= options_.max_session_num) {
                            acceptor_timer_.expires_after(options_.mgr_timer_dt);
                            co_await acceptor_timer_.async_wait(boost::asio::use_awaitable);
                            continue;
                        }

                        auto sessionPtr = std::make_shared<Session>(io_ptr_, logger_ptr_, http_dispatcher_ptr_);
                        sessionPtr->Initialize(session_options_ptr_);

                        co_await acceptor_.async_accept(sessionPtr->Socket(), boost::asio::use_awaitable);
                        MW_TRACE("Http svr accept a new connection, remote addr is {}",
                                 ibmw::common::util::SSToString(sessionPtr->Socket().remote_endpoint()));
                        sessionPtr->Start();

                        session_ptr_list_.emplace_back(sessionPtr);
                    } catch (const std::exception& e) {
                        MW_TRACE("Http svr accept connection get exception and exit, exception info: {}", e.what());
                    }
                }

                Shutdown();

                co_return;
            },
            boost::asio::detached);

        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                while (state_.load() == State::kStart) {
                    try {
                        mgr_timer_.expires_after(options_.mgr_timer_dt);
                        co_await mgr_timer_.async_wait(boost::asio::use_awaitable);

                        for (auto itr = session_ptr_list_.begin(); itr != session_ptr_list_.end();) {
                            if ((*itr)->IsRunning()) {
                                ++itr;
                            } else {
                                session_ptr_list_.erase(itr++);
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Http svr timer get exception and exit, exception info: {}", e.what());
                    }
                }

                Shutdown();

                co_return;
            },
            boost::asio::detached);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
            return;
        }

        auto self = this->shared_from_this();
        boost::asio::dispatch(mgr_strand_, [this, self]() {
            constexpr uint32_t stopStepCancelAcceptorTimer = 1;
            constexpr uint32_t stopStepCancelMgrTimer = 2;
            constexpr uint32_t stopStepCancelAcceptor = 3;
            constexpr uint32_t stopStepCloseAcceptor = 4;
            uint32_t stopStep = stopStepCancelAcceptorTimer;
            while (stopStep) {
                try {
                    switch (stopStep) {
                        case stopStepCancelAcceptorTimer:
                            acceptor_timer_.cancel();
                            ++stopStep;
                        case stopStepCancelMgrTimer:
                            mgr_timer_.cancel();
                            ++stopStep;
                        case stopStepCancelAcceptor:
                            acceptor_.cancel();
                            ++stopStep;
                        case stopStepCloseAcceptor:
                            acceptor_.close();
                            ++stopStep;
                        default:
                            stopStep = 0;
                            break;
                    }
                } catch (const std::exception& e) {
                    MW_WARN("Http svr stop get exception at step {}, exception info: {}", stopStep, e.what());
                    ++stopStep;
                }
            }

            for (auto& sessionPtr : session_ptr_list_) {
                sessionPtr->Shutdown();
            }

            session_ptr_list_.clear();
        });
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

private:
    struct SessionOptions {
        explicit SessionOptions(const Options& options)
            : doc_root(options.doc_root), max_no_data_duration(options.max_no_data_duration)
        {}

        std::string doc_root;
        std::chrono::nanoseconds max_no_data_duration;
    };

    class Session : public std::enable_shared_from_this<Session> {
    public:
        using Dispatcher =
            HttpDispatcher<Awaitable<void>(const std::shared_ptr<Session>&, const Request<ReqBodyType>&)>;

        Session(const std::shared_ptr<IOCtx>& ioPtr,
                const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr,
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
            boost::asio::co_spawn(
                session_socket_strand_,
                [this, self]() -> Awaitable<void> {
                    try {
                        namespace http = boost::beast::http;

                        boost::beast::flat_buffer buffer;

                        while (state_.load() == SessionState::kStart && !close_connect_flag_) {
                            http::request_parser<ReqBodyType> reqParser;
                            reqParser.eager(true);
                            constexpr uint64_t maxReqBodySize = 1024 * 1024 * 16;
                            reqParser.body_limit(maxReqBodySize);
                            size_t readDataSize =
                                co_await http::async_read(stream_, buffer, reqParser, boost::asio::use_awaitable);
                            MW_TRACE("Http svr session async read {} bytes from {}", readDataSize, RemoteAddr());
                            Request<ReqBodyType> req = reqParser.release();
                            tick_has_data_ = true;

                            // Check bad req
                            std::string_view badReqCheckRet = CheckBadRequest(req);
                            if (!badReqCheckRet.empty()) {
                                const auto& rsp = BadRequestHandle(req, badReqCheckRet);
                                close_connect_flag_ = rsp.need_eof();

                                MW_WARN(
                                    "Http svr session get bad request, remote addr {}, err msg: {}, "
                                    "close_connect_flag: {}",
                                    RemoteAddr(), badReqCheckRet, close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            // Check url
                            auto urlStruct = ibmw::common::util::ParseUrl(ToStdStringView(req.target()));
                            if (!urlStruct) {
                                const auto& rsp = BadRequestHandle(req, "Can not parse url");
                                close_connect_flag_ = rsp.need_eof();

                                MW_WARN(
                                    "Http svr session can not parse url: {}, remote addr {}, close_connect_flag: {}",
                                    ToStdStringView(req.target()), RemoteAddr(), close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            // Process handle-class requests
                            const auto& handle = http_dispatcher_ptr_->GetHttpHandle(urlStruct->path);
                            if (handle) {
                                req.set("Remote-Endpoint", ToBeastStringView(RemoteAddr()));
                                co_await handle(self, req);
                                continue;
                            }

                            // Process file-class requests
                            if (session_options_ptr_->doc_root.empty()) {
                                const auto& rsp = NotFoundHandle(req, urlStruct->path);
                                close_connect_flag_ = rsp.need_eof();

                                MW_WARN("Http svr session get 404, path: '{}', remote addr {}, close_connect_flag: {}",
                                        urlStruct->path, RemoteAddr(), close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            std::string path = PathCat(session_options_ptr_->doc_root, urlStruct->path);
                            if (urlStruct->path.empty() || urlStruct->path.back() == '/') {
                                path.append("index.html");
                            }

                            boost::beast::error_code ec;
                            http::file_body::value_type body;
                            body.open(path.c_str(), boost::beast::file_mode::scan, ec);

                            if (ec == boost::beast::errc::no_such_file_or_directory) {
                                const auto& rsp = NotFoundHandle(req, urlStruct->path);
                                close_connect_flag_ = rsp.need_eof();

                                MW_WARN("Http svr session get 404, path: '{}', remote addr {}, close_connect_flag: {}",
                                        urlStruct->path, RemoteAddr(), close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            if (ec) {
                                const auto& rsp = ServerErrorHandle(req, ec.message());
                                close_connect_flag_ = rsp.need_eof();

                                MW_WARN(
                                    "Http svr session get server error, err msg: {}, remote addr {}, "
                                    "close_connect_flag: {}",
                                    ec.message(), RemoteAddr(), close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            const auto size = body.size();

                            // Process head-class requests
                            if (req.method() == http::verb::head) {
                                Response<http::empty_body> rsp{http::status::ok, req.version()};
                                rsp.set(http::field::content_type, ToBeastStringView(MimeType(path)));
                                rsp.content_length(size);
                                rsp.keep_alive(req.keep_alive());

                                close_connect_flag_ = rsp.need_eof();

                                MW_TRACE("Http svr session get head request, remote addr {}, close_connect_flag: {}",
                                         RemoteAddr(), close_connect_flag_);
                                size_t writeDataSize =
                                    co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                                MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                                continue;
                            }

                            // Process file requests
                            Response<http::file_body> rsp{std::piecewise_construct, std::make_tuple(std::move(body)),
                                                          std::make_tuple(http::status::ok, req.version())};
                            rsp.set(http::field::content_type, ToBeastStringView(MimeType(path)));
                            rsp.content_length(size);
                            rsp.keep_alive(req.keep_alive());

                            close_connect_flag_ = rsp.need_eof();

                            MW_TRACE("Http svr session get file request, remote addr {}, close_connect_flag: {}",
                                     RemoteAddr(), close_connect_flag_);
                            size_t writeDataSize = co_await http::async_write(stream_, rsp, boost::asio::use_awaitable);
                            MW_TRACE("Http svr session async write {} bytes to {}", writeDataSize, RemoteAddr());
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Http svr session get exception and exit, remote addr {}, exception info: {}",
                                 RemoteAddr(), e.what());
                    }

                    Shutdown();

                    co_return;
                },
                boost::asio::detached);

            // Timer co
            boost::asio::co_spawn(
                session_mgr_strand_,
                [this, self]() -> Awaitable<void> {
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
                        MW_TRACE("Http svr session timer get exception and exit, remote addr {}, exception info: {}",
                                 RemoteAddr(), e.what());
                    }

                    Shutdown();

                    co_return;
                },
                boost::asio::detached);
        }

        void Shutdown()
        {
            if (std::atomic_exchange(&state_, SessionState::kShutdown) == SessionState::kShutdown) {
                return;
            }

            auto self = this->shared_from_this();
            boost::asio::dispatch(session_socket_strand_, [this, self]() {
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
                        MW_TRACE("Http svr session stop get exception at step {}, remote addr {}, exception info: {}",
                                 stopStep, RemoteAddr(), e.what());
                        ++stopStep;
                    }
                }
            });

            boost::asio::dispatch(session_mgr_strand_, [this, self]() {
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
                        MW_WARN(
                            "Http svr session mgr stop get exception at step {}, remote addr {}, exception info: {}",
                            stopStep, RemoteAddr(), e.what());
                        ++stopStep;
                    }
                }
            });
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

                // seconds::max() would overflow the nanoseconds parameter.
                auto handleTimeout = std::chrono::nanoseconds::max();
                auto reqTimeoutItr = req.find(boost::beast::http::field::timeout);
                if (reqTimeoutItr != req.end()) {
                    auto timeoutStr = ToStdStringView(reqTimeoutItr->value());
                    uint64_t timeoutS = 0;
                    auto [end, ec] =
                        std::from_chars(timeoutStr.data(), timeoutStr.data() + timeoutStr.size(), timeoutS);
                    constexpr uint64_t kMaxTimeoutS =
                        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::nanoseconds::max()).count();
                    // 0 means "not set" (and older clients round sub-second timeouts down to 0).
                    if (ec == std::errc() && end == timeoutStr.data() + timeoutStr.size() && timeoutS > 0 &&
                        timeoutS < kMaxTimeoutS) {
                        handleTimeout = std::chrono::seconds(timeoutS);
                    }
                }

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
                    MW_LOG(sessionPtr->GetLogger(), ibmw::common::util::kLogLevelTrace,
                           "Http svr session async write to {} suc.", sessionPtr->RemoteAddr());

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
        static std::string_view MimeType(std::string_view path)
        {
            auto const ext = [&path] {
                auto const pos = path.rfind('.');
                if (pos == std::string_view::npos) {
                    return std::string_view();
                }
                return path.substr(pos);
            }();

            const auto beastExt = ToBeastStringView(ext);
            const auto iequals = [beastExt](boost::beast::string_view rhs) {
                return boost::beast::iequals(beastExt, rhs);
            };
            if (iequals(".htm")) {
                return "text/html";
            }
            if (iequals(".html")) {
                return "text/html";
            }
            if (iequals(".php")) {
                return "text/html";
            }
            if (iequals(".css")) {
                return "text/css";
            }
            if (iequals(".txt")) {
                return "text/plain";
            }
            if (iequals(".js")) {
                return "application/javascript";
            }
            if (iequals(".json")) {
                return "application/json";
            }
            if (iequals(".xml")) {
                return "application/xml";
            }
            if (iequals(".swf")) {
                return "application/x-shockwave-flash";
            }
            if (iequals(".flv")) {
                return "video/x-flv";
            }
            if (iequals(".png")) {
                return "image/png";
            }
            if (iequals(".jpe")) {
                return "image/jpeg";
            }
            if (iequals(".jpeg")) {
                return "image/jpeg";
            }
            if (iequals(".jpg")) {
                return "image/jpeg";
            }
            if (iequals(".gif")) {
                return "image/gif";
            }
            if (iequals(".bmp")) {
                return "image/bmp";
            }
            if (iequals(".ico")) {
                return "image/vnd.microsoft.icon";
            }
            if (iequals(".tiff")) {
                return "image/tiff";
            }
            if (iequals(".tif")) {
                return "image/tiff";
            }
            if (iequals(".svg")) {
                return "image/svg+xml";
            }
            if (iequals(".svgz")) {
                return "image/svg+xml";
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
            if (req.method() != http::verb::get && req.method() != http::verb::head &&
                req.method() != http::verb::post && req.method() != http::verb::options) {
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

private:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    // IO CTX
    std::shared_ptr<IOCtx> io_ptr_;
    Strand mgr_strand_;      // Session pool operation strand
    Tcp::acceptor acceptor_; // Listener
    Timer acceptor_timer_;   // The sleep timer when the connection is full
    Timer mgr_timer_;        // Timer to manage session pool

    // Log handle
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    // Dispatcher
    std::shared_ptr<Session::Dispatcher> http_dispatcher_ptr_;

    // Options
    Options options_;

    // State
    std::atomic<State> state_ = State::kPreInit;

    // Session management
    std::shared_ptr<const SessionOptions> session_options_ptr_;
    std::list<std::shared_ptr<Session>> session_ptr_list_; // Session Pool
};

} // namespace ibmw::common::net
