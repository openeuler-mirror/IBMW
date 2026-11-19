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

    void Start()
    {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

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

        MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
                   "Method can only be called when state is 'Init'.");

        auto self = shared_from_this();
        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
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
                        MW_TRACE("Tcp svr accept a new connection, remote addr is {}",
                                 ibmw::common::util::SSToString(remoteEp));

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
            },
            boost::asio::detached);

        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                while (state_.load() == State::kStart) {
                    try {
                        mgr_timer_.expires_after(options_.mgr_timer_dt);
                        co_await mgr_timer_.async_wait(boost::asio::use_awaitable);

                        for (auto itr = session_ptr_map_.begin(); itr != session_ptr_map_.end();) {
                            if (itr->second->IsRunning()) {
                                ++itr;
                            } else {
                                session_ptr_map_.erase(itr++);
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Tcp svr timer get exception and exit, exception info: {}", e.what());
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

    void SendMsg(const Tcp::endpoint& ep, const std::shared_ptr<Streambuf>& msgBufPtr)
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

    class Session : public std::enable_shared_from_this<Session> {
    public:
        Session(const std::shared_ptr<IOCtx>& ioPtr,
                const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr,
                const std::shared_ptr<MsgHandle>& msgHandlePtr)
            : io_ptr_(ioPtr),
              session_socket_strand_(boost::asio::make_strand(*ioPtr)),
              sock_(session_socket_strand_),
              send_sig_timer_(session_socket_strand_),
              session_mgr_strand_(boost::asio::make_strand(*ioPtr)),
              timer_(session_mgr_strand_),
              logger_ptr_(loggerPtr),
              msg_handle_ptr_(msgHandlePtr)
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

        void Start(const Tcp::endpoint& remoteEp)
        {
            MW_REQUIRE(std::atomic_exchange(&state_, SessionState::kStart) == SessionState::kInit,
                       "Method can only be called when state is 'Init'.");

            remote_ep_ = remoteEp;
            remote_addr_ = ibmw::common::util::SSToString(remote_ep_);

            auto self = shared_from_this();

            // Sender co
            boost::asio::co_spawn(
                session_socket_strand_,
                [this, self]() -> Awaitable<void> {
                    try {
                        while (state_.load() == SessionState::kStart) {
                            while (!data_list_.empty()) {
                                std::list<std::shared_ptr<Streambuf>> tmpDataList;
                                tmpDataList.swap(data_list_);
                                // Stays counted until written (TRANS-028: bounds queued + in flight).
                                const size_t batchSize = queued_size_;

                                std::vector<char> headBuf(tmpDataList.size() * kHeadSize);

                                std::vector<boost::asio::const_buffer> dataBufVec;
                                dataBufVec.reserve(tmpDataList.size() * BUFFERS_PER_MSG);
                                size_t ct = 0;
                                for (auto& itr : tmpDataList) {
                                    headBuf[ct * kHeadSize] = kHeadByte1;
                                    headBuf[ct * kHeadSize + 1] = kHeadByte2;
                                    ibmw::common::util::SetBufFromUint32(&headBuf[ct * kHeadSize + HEAD_MSG_LEN_OFFSET],
                                                                         static_cast<uint32_t>(itr->size()));
                                    dataBufVec.emplace_back(
                                        boost::asio::const_buffer(&headBuf[ct * kHeadSize], kHeadSize));
                                    ++ct;

                                    dataBufVec.emplace_back(itr->data());
                                }

                                tick_has_data_ = true;
                                size_t writeDataSize =
                                    co_await boost::asio::async_write(sock_, dataBufVec, boost::asio::use_awaitable);
                                queued_size_ -= batchSize;
                                MW_TRACE("Tcp svr session async write {} bytes to {}.", writeDataSize, RemoteAddr());
                            }

                            queue_full_ = false; // drained: warn again on the next overflow
                            try {
                                send_sig_timer_.expires_after(SEND_SIG_IDLE_WAIT);
                                co_await send_sig_timer_.async_wait(boost::asio::use_awaitable);
                            } catch (const std::exception& e) {
                                MW_TRACE("Tcp svr session timer canceled, remote addr {}, exception info: {}",
                                         RemoteAddr(), e.what());
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_WARN("Tcp svr session send co get exception and exit, remote addr {}, exception info: {}",
                                RemoteAddr(), e.what());
                    }

                    Shutdown();

                    co_return;
                },
                boost::asio::detached);

            // Receiver co
            boost::asio::co_spawn(
                session_socket_strand_,
                [this, self]() -> Awaitable<void> {
                    try {
                        std::vector<char> headBuf(kHeadSize);
                        boost::asio::mutable_buffer asioHeadBuf(headBuf.data(), kHeadSize);

                        while (state_.load() == SessionState::kStart) {
                            size_t readDataSize = co_await boost::asio::async_read(
                                sock_, asioHeadBuf, boost::asio::transfer_exactly(kHeadSize),
                                boost::asio::use_awaitable);
                            MW_TRACE("Tcp svr session async read {} bytes from {} for head.", readDataSize,
                                     RemoteAddr());
                            tick_has_data_ = true;

                            // What a peer sends must not flood the log: the session ends
                            // here and these are limited across all sessions.
                            if (readDataSize != kHeadSize || headBuf[0] != kHeadByte1 || headBuf[1] != kHeadByte2)
                                [[unlikely]] {
                                MW_WARN_INTERVAL(kPeerLogIntervalMs,
                                                 "Get an invalid head, remote addr {}, read_data_size: {}, "
                                                 "head_buf[0]: {}, head_buf[1]: {}.",
                                                 RemoteAddr(), readDataSize, static_cast<uint8_t>(headBuf[0]),
                                                 static_cast<uint8_t>(headBuf[1]));
                                break;
                            }

                            uint32_t msgLen = ibmw::common::util::GetUint32FromBuf(&headBuf[2]);

                            // A client's keep-alive: tick_has_data_ above was all it is for.
                            if (msgLen == 0) {
                                continue;
                            }

                            if (msgLen > session_options_ptr_->max_recv_size) [[unlikely]] {
                                MW_WARN_INTERVAL(kPeerLogIntervalMs, "Msg too large, remote addr {}, size: {}.",
                                                 RemoteAddr(), msgLen);
                                break;
                            }

                            auto msgBuf = std::make_shared<Streambuf>();

                            // Up to kEagerRecvSize is reserved at once. A larger message
                            // first has to deliver kRecvProbeSize real bytes before the rest
                            // is reserved, so a bare header cannot make the server reserve
                            // max_recv_size; the cost is one copy of the probe.
                            size_t remaining = msgLen;
                            while (remaining > 0) {
                                const size_t chunk =
                                    (msgLen <= kEagerRecvSize || remaining < msgLen) ? remaining : kRecvProbeSize;
                                readDataSize = co_await boost::asio::async_read(sock_, msgBuf->prepare(chunk),
                                                                                boost::asio::transfer_exactly(chunk),
                                                                                boost::asio::use_awaitable);
                                MW_TRACE("Tcp svr session async read {} bytes from {}.", readDataSize, RemoteAddr());
                                tick_has_data_ = true;
                                msgBuf->commit(chunk);
                                remaining -= chunk;
                            }

                            // The handler may run after this session is gone.
                            boost::asio::post(*io_ptr_, [msgHandlePtr = msg_handle_ptr_, remoteEp = remote_ep_,
                                                         msgBuf]() { (*msgHandlePtr)(remoteEp, msgBuf); });
                        }
                    } catch (const std::exception& e) {
                        MW_WARN_INTERVAL(
                            kPeerLogIntervalMs,
                            "Tcp svr session recv co get exception and exit, remote addr {}, exception info: {}",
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
                                MW_TRACE("Tcp svr session exit due to timeout({}ms), remote addr {}.",
                                         std::chrono::duration_cast<std::chrono::milliseconds>(
                                             session_options_ptr_->max_no_data_duration)
                                             .count(),
                                         RemoteAddr());
                                break;
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Tcp svr session timer get exception and exit, remote addr {}, exception info: {}",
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

            auto self = shared_from_this();
            boost::asio::dispatch(session_socket_strand_, [this, self]() {
                constexpr uint32_t stopStepCancelSendSigTimer = 1;
                constexpr uint32_t stopStepShutdownSocket = 2;
                constexpr uint32_t stopStepCancelSocket = 3;
                constexpr uint32_t stopStepCloseSocket = 4;
                uint32_t stopStep = stopStepCancelSendSigTimer;
                while (stopStep) {
                    try {
                        switch (stopStep) {
                            case stopStepCancelSendSigTimer:
                                send_sig_timer_.cancel();
                                ++stopStep;
                            case stopStepShutdownSocket:
                                sock_.shutdown(Tcp::socket::shutdown_both);
                                ++stopStep;
                            case stopStepCancelSocket:
                                sock_.cancel();
                                ++stopStep;
                            case stopStepCloseSocket:
                                sock_.close();
                                ++stopStep;
                            default:
                                stopStep = 0;
                                break;
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Tcp svr session stop get exception at step {}, remote addr {}, exception info: {}",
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
                        MW_WARN("Tcp svr session mgr stop get exception at step {}, remote addr {}, exception info: {}",
                                stopStep, RemoteAddr(), e.what());
                        ++stopStep;
                    }
                }
            });
        }

        void SendMsg(const std::shared_ptr<Streambuf>& msgBufPtr)
        {
            auto self = shared_from_this();
            // Read here, next to the copy of msg_buf_ptr: a message fanned out to
            // several sessions has its (shared) cache line contended.
            const size_t msgSize = msgBufPtr->size();
            boost::asio::dispatch(session_socket_strand_, [this, self, msgBufPtr, msgSize]() {
                if (state_.load() != SessionState::kStart) [[unlikely]] {
                    MW_WARN("Tcp svr session is closed, will not send current msg.");
                    return;
                }

                if (data_list_.empty()) {
                    send_sig_timer_.cancel();
                } else if (queued_size_ + msgSize > session_options_ptr_->max_send_queue_size) [[unlikely]] {
                    OnSendQueueFull();
                    return;
                }
                queued_size_ += msgSize;
                data_list_.emplace_back(msgBufPtr);
            });
        }

        const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

        Tcp::socket& Socket() { return sock_; }

        std::string_view RemoteAddr() const { return remote_addr_; }

        bool IsRunning() const { return state_.load() == SessionState::kStart; }

    private:
        [[gnu::cold, gnu::noinline]] void OnSendQueueFull()
        {
            if (queue_full_) {
                return;
            }
            queue_full_ = true;
            MW_WARN("Tcp svr session send queue to {} is full ({} bytes), dropping messages.", RemoteAddr(),
                    queued_size_);
        }

        enum class SessionState : uint32_t {
            kPreInit,
            kInit,
            kStart,
            kShutdown,
        };

        // IO CTX
        std::shared_ptr<IOCtx> io_ptr_;
        Strand session_socket_strand_;
        Tcp::socket sock_;
        Timer send_sig_timer_;
        Strand session_mgr_strand_;
        Timer timer_;

        // Log handle
        std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

        // Msg processing handle
        std::shared_ptr<MsgHandle> msg_handle_ptr_;

        // Options
        std::shared_ptr<const SessionOptions> session_options_ptr_;

        // State
        std::atomic<SessionState> state_ = SessionState::kPreInit;

        // misc
        Tcp::endpoint remote_ep_;
        std::string remote_addr_;
        std::atomic_bool tick_has_data_ = false;
        std::list<std::shared_ptr<Streambuf>> data_list_;
        size_t queued_size_ = 0; // bytes in data_list_ and being written
        bool queue_full_ = false;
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
