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

// Connection session of AsioTcpServer. Only included by net_base/asio_tcp_svr.h,
// after the declaration of AsioTcpServer.

#include <atomic>
#include <chrono>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio.hpp>

#include "base/buffer_util.h"
#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::common::net {

class AsioTcpServer::Session : public std::enable_shared_from_this<AsioTcpServer::Session> {
public:
    Session(const std::shared_ptr<IOCtx>& ioPtr, const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr,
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
        boost::asio::co_spawn(session_socket_strand_, SendLoop(self), boost::asio::detached);

        // Receiver co
        boost::asio::co_spawn(session_socket_strand_, RecvLoop(self), boost::asio::detached);

        // Timer co
        boost::asio::co_spawn(session_mgr_strand_, TimerLoop(self), boost::asio::detached);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, SessionState::kShutdown) == SessionState::kShutdown) {
            return;
        }

        auto self = shared_from_this();
        boost::asio::dispatch(session_socket_strand_, [this, self]() { StopSocket(); });
        boost::asio::dispatch(session_mgr_strand_, [this, self]() { StopTimer(); });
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
    // Fills one head per queued message and the buffer list (head, body, head, body, ...) to write.
    static inline void FillSendBuffers(const std::list<std::shared_ptr<Streambuf>>& dataList,
                                       std::vector<char>& headBuf, std::vector<boost::asio::const_buffer>& dataBufVec)
    {
        size_t ct = 0;
        for (const auto& itr : dataList) {
            headBuf[ct * kHeadSize] = kHeadByte1;
            headBuf[ct * kHeadSize + 1] = kHeadByte2;
            ibmw::common::util::SetBufFromUint32(&headBuf[ct * kHeadSize + HEAD_MSG_LEN_OFFSET],
                                                 static_cast<uint32_t>(itr->size()));
            dataBufVec.emplace_back(boost::asio::const_buffer(&headBuf[ct * kHeadSize], kHeadSize));
            ++ct;

            dataBufVec.emplace_back(itr->data());
        }
    }

    Awaitable<void> SendLoop([[maybe_unused]] std::shared_ptr<Session> self)
    {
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
                    FillSendBuffers(tmpDataList, headBuf, dataBufVec);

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
                    MW_TRACE("Tcp svr session timer canceled, remote addr {}, exception info: {}", RemoteAddr(),
                             e.what());
                }
            }
        } catch (const std::exception& e) {
            MW_WARN("Tcp svr session send co get exception and exit, remote addr {}, exception info: {}", RemoteAddr(),
                    e.what());
        }

        Shutdown();

        co_return;
    }

    // What a peer sends must not flood the log: the session ends on a bad
    // head and these are limited across all sessions.
    bool IsValidHead(size_t readDataSize, const std::vector<char>& headBuf) const
    {
        if (readDataSize != kHeadSize || headBuf[0] != kHeadByte1 || headBuf[1] != kHeadByte2) [[unlikely]] {
            MW_WARN_INTERVAL(kPeerLogIntervalMs,
                             "Get an invalid head, remote addr {}, read_data_size: {}, "
                             "head_buf[0]: {}, head_buf[1]: {}.",
                             RemoteAddr(), readDataSize, static_cast<uint8_t>(headBuf[0]),
                             static_cast<uint8_t>(headBuf[1]));
            return false;
        }
        return true;
    }

    Awaitable<void> RecvLoop([[maybe_unused]] std::shared_ptr<Session> self)
    {
        try {
            std::vector<char> headBuf(kHeadSize);
            boost::asio::mutable_buffer asioHeadBuf(headBuf.data(), kHeadSize);

            while (state_.load() == SessionState::kStart) {
                size_t readDataSize = co_await boost::asio::async_read(
                    sock_, asioHeadBuf, boost::asio::transfer_exactly(kHeadSize), boost::asio::use_awaitable);
                MW_TRACE("Tcp svr session async read {} bytes from {} for head.", readDataSize, RemoteAddr());
                tick_has_data_ = true;

                if (!IsValidHead(readDataSize, headBuf)) [[unlikely]] {
                    break;
                }

                uint32_t msgLen = ibmw::common::util::GetUint32FromBuf(&headBuf[2]);

                // A client's keep-alive: tick_has_data_ above was all it is for.
                if (msgLen == 0) {
                    continue;
                }

                if (msgLen > session_options_ptr_->max_recv_size) [[unlikely]] {
                    MW_WARN_INTERVAL(kPeerLogIntervalMs, "Msg too large, remote addr {}, size: {}.", RemoteAddr(),
                                     msgLen);
                    break;
                }

                auto msgBuf = std::make_shared<Streambuf>();

                // Up to kEagerRecvSize is reserved at once. A larger message
                // first has to deliver kRecvProbeSize real bytes before the rest
                // is reserved, so a bare header cannot make the server reserve
                // max_recv_size; the cost is one copy of the probe.
                size_t remaining = msgLen;
                while (remaining > 0) {
                    const size_t chunk = (msgLen <= kEagerRecvSize || remaining < msgLen) ? remaining : kRecvProbeSize;
                    readDataSize = co_await boost::asio::async_read(sock_, msgBuf->prepare(chunk),
                                                                    boost::asio::transfer_exactly(chunk),
                                                                    boost::asio::use_awaitable);
                    MW_TRACE("Tcp svr session async read {} bytes from {}.", readDataSize, RemoteAddr());
                    tick_has_data_ = true;
                    msgBuf->commit(chunk);
                    remaining -= chunk;
                }

                // The handler may run after this session is gone.
                boost::asio::post(*io_ptr_, [msgHandlePtr = msg_handle_ptr_, remoteEp = remote_ep_, msgBuf]() {
                    (*msgHandlePtr)(remoteEp, msgBuf);
                });
            }
        } catch (const std::exception& e) {
            MW_WARN_INTERVAL(kPeerLogIntervalMs,
                             "Tcp svr session recv co get exception and exit, remote addr {}, exception info: {}",
                             RemoteAddr(), e.what());
        }

        Shutdown();

        co_return;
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
                    MW_TRACE("Tcp svr session exit due to timeout({}ms), remote addr {}.",
                             std::chrono::duration_cast<std::chrono::milliseconds>(
                                 session_options_ptr_->max_no_data_duration)
                                 .count(),
                             RemoteAddr());
                    break;
                }
            }
        } catch (const std::exception& e) {
            MW_TRACE("Tcp svr session timer get exception and exit, remote addr {}, exception info: {}", RemoteAddr(),
                     e.what());
        }

        Shutdown();

        co_return;
    }

    void StopSocket()
    {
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
                MW_TRACE("Tcp svr session stop get exception at step {}, remote addr {}, exception info: {}", stopStep,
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
                MW_WARN("Tcp svr session mgr stop get exception at step {}, remote addr {}, exception info: {}",
                        stopStep, RemoteAddr(), e.what());
                ++stopStep;
            }
        }
    }

    [[gnu::cold, gnu::noinline]] void OnSendQueueFull()
    {
        if (queue_full_) {
            return;
        }
        queue_full_ = true;
        MW_WARN("Tcp svr session send queue to {} is full ({} bytes), dropping messages.", RemoteAddr(), queued_size_);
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

} // namespace ibmw::common::net
