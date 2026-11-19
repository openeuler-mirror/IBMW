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

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include <boost/asio.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>

#include "grpc_ext/client/options.h"
#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/http2/client_session.h"
#include "grpc_ext/http2/request.h"
#include "grpc_ext/http2/response.h"
#include "net_base/http_dispatcher.h"
#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::extensions::grpc_extension::client {

using IOCtx = boost::asio::io_context;
using Tcp = boost::asio::ip::tcp;
using Strand = boost::asio::strand<IOCtx::executor_type>;
using Timer = boost::asio::steady_timer;

namespace asio = boost::asio;

template <class T>
using Awaitable = asio::awaitable<T>;

using Request = http2::Request;
using RequestPtr = std::shared_ptr<Request>;

using Response = http2::Response;
using ResponsePtr = std::shared_ptr<Response>;

using HttpHandleType = Awaitable<void>(const RequestPtr&, ResponsePtr&);

using HttpHandle = std::function<HttpHandleType>;

namespace net = ibmw::common::net;
using Dispatcher = net::HttpDispatcher<HttpHandleType>;

namespace chrono = std::chrono;
namespace asio = boost::asio;

using asio::experimental::awaitable_operators::operator||;

class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(const std::shared_ptr<boost::asio::io_context>& ioPtr,
               const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr)
        : io_ptr_(ioPtr),
          socket_strand_(asio::make_strand(*ioPtr)),
          socket_(socket_strand_),
          mgr_strand_(asio::make_strand(*ioPtr)),
          timer_(socket_strand_),
          logger_ptr_(loggerPtr)
    {}

    ~Connection() = default;

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void Initialize(const std::shared_ptr<const ConnectionOptions>& optionsPtr)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, ConnectionState::kInit) == ConnectionState::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ptr_ = optionsPtr;
        nghttp2_session_.InitSession(optionsPtr->http2_settings);
    }

    void Start()
    {
        MW_REQUIRE(std::atomic_exchange(&state_, ConnectionState::kStart) == ConnectionState::kInit,
                   "Method can only be called when state is 'Init'.");

        auto self = this->shared_from_this();

        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                try {
                    while (state_.load() == ConnectionState::kStart) {
                        timer_.expires_after(options_ptr_->max_no_data_duration);
                        co_await timer_.async_wait(boost::asio::use_awaitable);

                        if (!tick_has_data_) {
                            MW_TRACE(
                                "Http2 cli session exit due to timeout({} ms), remote addr {}",
                                chrono::duration_cast<chrono::milliseconds>(options_ptr_->max_no_data_duration).count(),
                                RemoteAddr());
                            break;
                        }

                        tick_has_data_ = false;
                    }
                } catch (const std::exception& e) {
                    MW_TRACE("Http2 cli session got exception and exit, remote addr {}, exception info: {}",
                             RemoteAddr(), e.what());
                }

                Shutdown();

                co_return;
            },
            boost::asio::detached);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, ConnectionState::kShutdown) == ConnectionState::kShutdown) {
            return;
        }

        auto self = shared_from_this();
        boost::asio::dispatch(socket_strand_, [this, self]() {
            try {
                socket_.shutdown(Tcp::socket::shutdown_both);
                socket_.cancel();
                socket_.close();
            } catch (const std::exception& e) {
                MW_TRACE("Http cli session shutdown failed, remote addr {}, exception info: {}", RemoteAddr(),
                         e.what());
            }
        });

        boost::asio::dispatch(mgr_strand_, [this, self]() {
            try {
                timer_.cancel();
            } catch (const std::exception& e) {
                MW_TRACE("Http cli session mgr shutdown failed, remote addr {}, exception info: {}", RemoteAddr(),
                         e.what());
            }
        });
    }

    Awaitable<ResponsePtr> HttpSendRecvCo(const RequestPtr& reqPtr,
                                          std::chrono::nanoseconds timeout = std::chrono::seconds(5))
    {
        return boost::asio::co_spawn(
            socket_strand_,
            [this, reqPtr, timeout]() -> Awaitable<ResponsePtr> {
                MW_REQUIRE(state_.load() == ConnectionState::kStart,
                           "Method can only be called when state is 'Start'.");

                try {
                    auto startTimePoint = chrono::steady_clock::now();
                    chrono::nanoseconds curDuration;

                    if (first_time_entry_) [[unlikely]] {
                        first_time_entry_ = false;
                        curDuration = co_await ConnectCo(startTimePoint, timeout);
                    }

                    SubmitRequest(reqPtr, timeout - curDuration);

                    while (nghttp2_session_.ResponseListEmpty()) {
                        curDuration = chrono::steady_clock::now() - startTimePoint;
                        MW_REQUIRE(curDuration < timeout, "Timeout before write.");

                        // Write
                        http2::SimpleBuffer sendBuf(SEND_BUFFER_CAPACITY);
                        GetSendMessage(sendBuf);
                        if (!sendBuf.Empty()) {
                            MW_TRACE("Http2 cli session async write, remote addr {}, send_buf size: {}", RemoteAddr(),
                                     sendBuf.GetStringView().size());
                            auto writeTimer = asio::steady_timer(socket_strand_, timeout - curDuration);
                            auto writeResult =
                                co_await (asio::async_write(socket_, asio::buffer(sendBuf.GetStringView()),
                                                            asio::use_awaitable) ||
                                          writeTimer.async_wait(asio::use_awaitable));
                            OnWritten(writeTimer, writeResult);
                        }

                        curDuration = chrono::steady_clock::now() - startTimePoint;
                        MW_REQUIRE(curDuration < timeout, "Timeout after write.");

                        // Read
                        std::array<uint8_t, READ_BUFFER_SIZE> buf;
                        auto readTimer = asio::steady_timer(socket_strand_, timeout - curDuration);
                        auto readResult = co_await (socket_.async_read_some(asio::buffer(buf), asio::use_awaitable) ||
                                                    readTimer.async_wait(asio::use_awaitable));
                        OnRead(readTimer, buf.data(), readResult);
                    }

                    co_return TakeResponse();
                } catch (const std::exception& e) {
                    Shutdown();
                    MW_WARN_THROW("Http2 cli session send & recv failed and exit, remote addr {}, exception info: {}",
                                  RemoteAddr(), e.what());
                }
            },
            boost::asio::use_awaitable);
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    bool CheckIdleAndUse()
    {
        bool isIdle = std::atomic_exchange(&idle_flag_, false);
        return isIdle && state_ == ConnectionState::kStart;
    }

    std::string_view RemoteAddr() const { return remote_addr_; }

    bool IsRunning() const { return state_ == ConnectionState::kStart; }

private:
    static constexpr size_t SEND_BUFFER_CAPACITY = 8192;
    static constexpr size_t READ_BUFFER_SIZE = 65536;

    // First request only: resolves and connects within `timeout` from
    // `startTimePoint`. Returns the time taken since `startTimePoint`.
    Awaitable<chrono::nanoseconds> ConnectCo(chrono::steady_clock::time_point startTimePoint,
                                             chrono::nanoseconds timeout)
    {
        // resolve
        asio::ip::tcp::resolver resolver(socket_strand_);
        auto const dst =
            co_await resolver.async_resolve(options_ptr_->host, options_ptr_->service, asio::use_awaitable);

        chrono::nanoseconds curDuration = chrono::steady_clock::now() - startTimePoint;
        auto connectTimeout = timeout - curDuration;
        MW_REQUIRE(connectTimeout > chrono::nanoseconds::zero(), "Timeout before connection attempt.");

        asio::steady_timer connectTimer(socket_strand_, connectTimeout);

        co_await (asio::async_connect(socket_, dst, asio::use_awaitable) ||
                  connectTimer.async_wait(asio::use_awaitable));

        MW_REQUIRE(connectTimer.expiry() >= chrono::steady_clock::now(), "Timeout for connection attempt.");
        MW_REQUIRE(socket_.is_open(), "Failed to connect to server.");

        remote_addr_ = ibmw::common::util::SSToString(socket_.remote_endpoint());
        MW_TRACE("Http2 cli session async connect, remote addr {}.", RemoteAddr());
        co_return curDuration;
    }

    // Submits the request to the http2 session; `remaining` is only logged.
    void SubmitRequest(const RequestPtr& reqPtr, chrono::nanoseconds remaining)
    {
        MW_TRACE("Http2 cli session async write, remote addr {}, timeout {}ms.", RemoteAddr(),
                 chrono::duration_cast<chrono::milliseconds>(remaining).count());
        int submitOk = nghttp2_session_.SubmitRequest(reqPtr);
        MW_REQUIRE(submitOk == 0, "Failed to submit request.");
    }

    void GetSendMessage(http2::SimpleBuffer& sendBuf)
    {
        auto ret = nghttp2_session_.GetSendMessage(sendBuf);
        MW_REQUIRE(ret == 0, "Failed to get send message.");
    }

    // Checks that the write finished in time, then counts it as data.
    template <class WriteResult>
    void OnWritten(const asio::steady_timer& writeTimer, const WriteResult& writeResult)
    {
        MW_REQUIRE(writeTimer.expiry() >= chrono::steady_clock::now(), "Timeout for write.");
        size_t nwrite = std::get<0>(writeResult);
        MW_TRACE("Http2 cli session write {} bytes to {}.", nwrite, RemoteAddr());
        tick_has_data_ = true;
    }

    // Checks that the read finished in time, then passes the data to the http2 session.
    template <class ReadResult>
    void OnRead(const asio::steady_timer& readTimer, const uint8_t* data, const ReadResult& readResult)
    {
        MW_REQUIRE(readTimer.expiry() >= chrono::steady_clock::now(), "Timeout for read.");
        size_t nread = std::get<0>(readResult);
        MW_TRACE("Http2 cli session read {} bytes from {}.", nread, RemoteAddr());
        tick_has_data_ = true;

        nghttp2_session_.ParseRecvMessage(std::string_view(reinterpret_cast<const char*>(data), nread));
    }

    // Marks the connection idle and returns its only response.
    ResponsePtr TakeResponse()
    {
        idle_flag_ = true;

        auto rspList = nghttp2_session_.GetFullResponseList();

        auto rspListSize = std::distance(rspList.begin(), rspList.end());
        MW_REQUIRE(rspListSize == 1, "Response list size is not 1.");
        return rspList.front();
    }

    enum class ConnectionState : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    std::shared_ptr<IOCtx> io_ptr_;
    Strand socket_strand_;
    Tcp::socket socket_;
    Strand mgr_strand_;
    Timer timer_;

    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    std::shared_ptr<const ConnectionOptions> options_ptr_;

    std::atomic<ConnectionState> state_ = ConnectionState::kPreInit;

    std::atomic_bool idle_flag_ = false;
    std::string remote_addr_;
    std::atomic_bool tick_has_data_ = false;
    bool first_time_entry_ = true;

    http2::ClientSession nghttp2_session_;
};

} // namespace ibmw::extensions::grpc_extension::client
