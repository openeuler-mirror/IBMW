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
#include <chrono>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>

#include <boost/asio.hpp>

#include "net_base/asio_endpoint_hash.h"
#include "base/buffer_util.h"
#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::common::net {

class AsioTcpServer : public std::enable_shared_from_this<AsioTcpServer> {
public:
    using IOCtx = boost::asio::io_context;
    using Tcp = boost::asio::ip::tcp;
    using Strand = boost::asio::strand<IOCtx::executor_type>;
    using Timer = boost::asio::steady_timer;
    using Streambuf = boost::asio::streambuf;

    template <class T>
    using Awaitable = boost::asio::awaitable<T>;

    using MsgHandle = std::function<void(const Tcp::endpoint&, const std::shared_ptr<Streambuf>&)>;

    struct Options {
        /// Listening address
        Tcp::endpoint ep = Tcp::endpoint{boost::asio::ip::address_v4::loopback(), 57634};

        /// Maximum number of connections
        size_t max_session_num = 1000000;

        /// Managing coroutine timer intervals
        std::chrono::nanoseconds mgr_timer_dt = std::chrono::seconds(10);

        /// Maximum time without data
        std::chrono::nanoseconds max_no_data_duration = std::chrono::seconds(300);

        /// Maximum package size
        uint32_t max_recv_size = 1024 * 1024 * 16;

        /// Maximum bytes queued for sending per session (TRANS-028): a peer that
        /// reads slower than messages are sent makes new messages be dropped
        /// instead of growing memory without bound. A message is always queued
        /// if the queue is empty.
        size_t max_send_queue_size = 256 * 1024 * 1024;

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

    explicit AsioTcpServer(const std::shared_ptr<IOCtx>& ioPtr)
        : io_ptr_(ioPtr),
          mgr_strand_(boost::asio::make_strand(*io_ptr_)),
          acceptor_(mgr_strand_),
          acceptor_timer_(mgr_strand_),
          mgr_timer_(mgr_strand_),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>())
    {}

    ~AsioTcpServer() = default;

    AsioTcpServer(const AsioTcpServer&) = delete;
    AsioTcpServer& operator=(const AsioTcpServer&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = loggerPtr;
    }

    template <typename... Args>
        requires std::constructible_from<MsgHandle, Args...>
    void RegisterMsgHandle(Args&&... args)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        msg_handle_ptr_ = std::make_shared<MsgHandle>(std::forward<Args>(args)...);
    }

    void Initialize(const Options& options)
    {
        MW_REQUIRE(msg_handle_ptr_, "Msg handle is not set before initialize.");

        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = Options::Verify(options);
        session_options_ptr_ = std::make_shared<SessionOptions>(options_);
    }

    void Start();

    void Shutdown();

    void SendMsg(const Tcp::endpoint& ep, const std::shared_ptr<Streambuf>& msgBufPtr);

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    bool IsRunning() const { return state_.load() == State::kStart; }

private:
    // | 2byte magicnum | 4byte msglen |
    static constexpr size_t kHeadSize = 6;
    static constexpr size_t HEAD_MSG_LEN_OFFSET = 2;
    // Each message is written as two buffers: its head and its body.
    static constexpr size_t BUFFERS_PER_MSG = 2;
    static constexpr char kHeadByte1 = 'Y';
    static constexpr char kHeadByte2 = 'T';
    static constexpr size_t kEagerRecvSize = 4 * 1024 * 1024;
    static constexpr size_t kRecvProbeSize = 256 * 1024;
    static constexpr uint64_t kPeerLogIntervalMs = 1000;
    // Idle wait of the send coroutine; sending a message cancels it early.
    static constexpr std::chrono::seconds SEND_SIG_IDLE_WAIT{3600};

    struct SessionOptions {
        explicit SessionOptions(const Options& options)
            : max_no_data_duration(options.max_no_data_duration),
              max_recv_size(options.max_recv_size),
              max_send_queue_size(options.max_send_queue_size)
        {}

        std::chrono::nanoseconds max_no_data_duration;
        uint32_t max_recv_size;
        size_t max_send_queue_size;
    };

    class Session;

    void Listen();
    Awaitable<void> AcceptLoop(std::shared_ptr<AsioTcpServer> self);
    Awaitable<void> ManageSessionsLoop(std::shared_ptr<AsioTcpServer> self);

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

    // Msg processing handle
    std::shared_ptr<MsgHandle> msg_handle_ptr_;

    // Options
    Options options_;

    // State
    std::atomic<State> state_ = State::kPreInit;

    // Session management
    std::shared_ptr<const SessionOptions> session_options_ptr_;
    std::unordered_map<Tcp::endpoint, std::shared_ptr<Session>, AsioEndpointHash> session_ptr_map_;
};

} // namespace ibmw::common::net

#include "net_base/asio_tcp_svr_session.h"

namespace ibmw::common::net {

inline void AsioTcpServer::Listen()
{
    // Bind synchronously (no async operation exists yet) so a failure is
    // reported to the caller instead of being lost in a detached coroutine.
    boost::system::error_code ec;
    acceptor_.open(options_.ep.protocol(), ec);
    if (!ec) {
        acceptor_.set_option(Tcp::acceptor::reuse_address(true), ec);
    }
    if (!ec) {
        acceptor_.bind(options_.ep, ec);
    }
    if (!ec) {
        acceptor_.listen(Tcp::acceptor::max_listen_connections, ec);
    }
    if (ec) {
        boost::system::error_code ignored;
        acceptor_.close(ignored);
        MW_THROW("Tcp svr failed to listen on {}: {}.", ibmw::common::util::SSToString(options_.ep), ec.message());
    }
}

inline AsioTcpServer::Awaitable<void> AsioTcpServer::AcceptLoop([[maybe_unused]] std::shared_ptr<AsioTcpServer> self)
{
    while (state_.load() == State::kStart) {
        try {
            // If the number of connections reaches the upper limit, wait for a while before trying
            if (session_ptr_map_.size() >= options_.max_session_num) {
                acceptor_timer_.expires_after(options_.mgr_timer_dt);
                co_await acceptor_timer_.async_wait(boost::asio::use_awaitable);
                continue;
            }

            auto sessionPtr = std::make_shared<Session>(io_ptr_, logger_ptr_, msg_handle_ptr_);
            sessionPtr->Initialize(session_options_ptr_);

            co_await acceptor_.async_accept(sessionPtr->Socket(), boost::asio::use_awaitable);

            // The peer may already be gone: skip it instead of throwing.
            boost::system::error_code ec;
            auto remoteEp = sessionPtr->Socket().remote_endpoint(ec);
            if (ec) {
                MW_TRACE("Tcp svr accepted connection is already closed: {}", ec.message());
                sessionPtr->Socket().close(ec);
                continue;
            }
            MW_TRACE("Tcp svr accept a new connection, remote addr is {}", ibmw::common::util::SSToString(remoteEp));

            // Registered before Start (same strand as SendMsg); a stale
            // session with a reused endpoint is shut down and replaced.
            auto [itr, inserted] = session_ptr_map_.try_emplace(remoteEp, sessionPtr);
            if (!inserted) {
                itr->second->Shutdown();
                itr->second = sessionPtr;
            }
            sessionPtr->Start(remoteEp);
        } catch (const std::exception& e) {
            MW_TRACE("Tcp svr accept connection get exception and exit, exception info: {}", e.what());
        }
    }

    Shutdown();

    co_return;
}

inline AsioTcpServer::Awaitable<void> AsioTcpServer::ManageSessionsLoop(
    [[maybe_unused]] std::shared_ptr<AsioTcpServer> self)
{
    while (state_.load() == State::kStart) {
        try {
            mgr_timer_.expires_after(options_.mgr_timer_dt);
            co_await mgr_timer_.async_wait(boost::asio::use_awaitable);

            std::erase_if(session_ptr_map_, [](const auto& item) { return !item.second->IsRunning(); });
        } catch (const std::exception& e) {
            MW_TRACE("Tcp svr timer get exception and exit, exception info: {}", e.what());
        }
    }

    Shutdown();

    co_return;
}

inline void AsioTcpServer::Start()
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    Listen();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    auto self = shared_from_this();
    boost::asio::co_spawn(mgr_strand_, AcceptLoop(self), boost::asio::detached);
    boost::asio::co_spawn(mgr_strand_, ManageSessionsLoop(self), boost::asio::detached);
}

inline void AsioTcpServer::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    auto self = shared_from_this();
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
                MW_WARN("Tcp svr stop get exception at step {}, exception info: {}", stopStep, e.what());
                ++stopStep;
            }
        }

        for (auto& sessionPtr : session_ptr_map_) {
            sessionPtr.second->Shutdown();
        }

        session_ptr_map_.clear();
    });
}

inline void AsioTcpServer::SendMsg(const Tcp::endpoint& ep, const std::shared_ptr<Streambuf>& msgBufPtr)
{
    auto self = shared_from_this();
    boost::asio::dispatch(mgr_strand_, [this, self, ep, msgBufPtr]() {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("Tcp svr is closed, will not send current msg.");
            return;
        }

        auto finditr = session_ptr_map_.find(ep);
        if (finditr == session_ptr_map_.end()) {
            MW_WARN("Tcp svr can not find endpoint {} in session map", ibmw::common::util::SSToString(ep));
            return;
        }

        auto sessionPtr = finditr->second;
        if (sessionPtr && sessionPtr->IsRunning()) {
            sessionPtr->SendMsg(msgBufPtr);
        }
    });
}

} // namespace ibmw::common::net
