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

    explicit AsioHttpServer(const std::shared_ptr<IOCtx>& ioPtr);

    ~AsioHttpServer() = default;

    AsioHttpServer(const AsioHttpServer&) = delete;
    AsioHttpServer& operator=(const AsioHttpServer&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = loggerPtr;
    }

    template <typename RspBodyType = boost::beast::http::string_body>
    void RegisterHttpHandleFunc(std::string_view pattern, HttpHandle<RspBodyType>&& handle);

    void Initialize(const Options& options)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = Options::Verify(options);
        session_options_ptr_ = std::make_shared<SessionOptions>(options_);
    }

    void Start();

    void Shutdown();

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

private:
    struct SessionOptions {
        explicit SessionOptions(const Options& options)
            : doc_root(options.doc_root), max_no_data_duration(options.max_no_data_duration)
        {}

        std::string doc_root;
        std::chrono::nanoseconds max_no_data_duration;
    };

    class Session;
    using SessionDispatcher =
        HttpDispatcher<Awaitable<void>(const std::shared_ptr<Session>&, const Request<ReqBodyType>&)>;

    void Listen();
    Awaitable<void> AcceptLoop(std::shared_ptr<AsioHttpServer> self);
    Awaitable<void> ManageSessionsLoop(std::shared_ptr<AsioHttpServer> self);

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
    std::shared_ptr<SessionDispatcher> http_dispatcher_ptr_;

    // Options
    Options options_;

    // State
    std::atomic<State> state_ = State::kPreInit;

    // Session management
    std::shared_ptr<const SessionOptions> session_options_ptr_;
    std::list<std::shared_ptr<Session>> session_ptr_list_; // Session Pool
};

} // namespace ibmw::common::net

#include "net_base/asio_http_svr_session.h"

namespace ibmw::common::net {

inline AsioHttpServer::AsioHttpServer(const std::shared_ptr<IOCtx>& ioPtr)
    : io_ptr_(ioPtr),
      mgr_strand_(boost::asio::make_strand(*io_ptr_)),
      acceptor_(mgr_strand_),
      acceptor_timer_(mgr_strand_),
      mgr_timer_(mgr_strand_),
      logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()),
      http_dispatcher_ptr_(std::make_shared<SessionDispatcher>())
{}

template <typename RspBodyType>
void AsioHttpServer::RegisterHttpHandleFunc(std::string_view pattern, HttpHandle<RspBodyType>&& handle)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    http_dispatcher_ptr_->RegisterHttpHandle(pattern, Session::GenHttpDispatcherHandle(std::move(handle)));
}

inline void AsioHttpServer::Listen()
{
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
}

inline AsioHttpServer::Awaitable<void> AsioHttpServer::AcceptLoop([[maybe_unused]] std::shared_ptr<AsioHttpServer> self)
{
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
}

inline AsioHttpServer::Awaitable<void> AsioHttpServer::ManageSessionsLoop(
    [[maybe_unused]] std::shared_ptr<AsioHttpServer> self)
{
    while (state_.load() == State::kStart) {
        try {
            mgr_timer_.expires_after(options_.mgr_timer_dt);
            co_await mgr_timer_.async_wait(boost::asio::use_awaitable);

            session_ptr_list_.remove_if(
                [](const std::shared_ptr<Session>& sessionPtr) { return !sessionPtr->IsRunning(); });
        } catch (const std::exception& e) {
            MW_TRACE("Http svr timer get exception and exit, exception info: {}", e.what());
        }
    }

    Shutdown();

    co_return;
}

inline void AsioHttpServer::Start()
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    Listen();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    auto self = this->shared_from_this();
    boost::asio::co_spawn(mgr_strand_, AcceptLoop(self), boost::asio::detached);
    boost::asio::co_spawn(mgr_strand_, ManageSessionsLoop(self), boost::asio::detached);
}

inline void AsioHttpServer::Shutdown()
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

} // namespace ibmw::common::net
