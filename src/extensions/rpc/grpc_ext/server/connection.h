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
#include <cstdint>
#include <memory>
#include <string>

#include <boost/asio.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>

#include "boost/asio/detached.hpp"
#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/http2/request.h"
#include "grpc_ext/http2/response.h"
#include "grpc_ext/http2/server_session.h"
#include "grpc_ext/server/options.h"
#include "grpc_ext/server/recv_dump.h"
#include "net_base/http_dispatcher.h"
#include "base/string_util.h"

namespace ibmw::extensions::grpc_extension::server {

using IOCtx = boost::asio::io_context;
using Strand = boost::asio::strand<boost::asio::io_context::executor_type>;
using Timer = boost::asio::steady_timer;

template <class T>
using Awaitable = boost::asio::awaitable<T>;

using Request = http2::Request;
using RequestPtr = std::shared_ptr<Request>;

using Response = http2::Response;
using ResponsePtr = std::shared_ptr<Response>;

using HttpHandle = std::function<Awaitable<void>(const RequestPtr&, ResponsePtr&)>;

namespace net = ibmw::common::net;
using Dispatcher = net::HttpDispatcher<Awaitable<void>(const RequestPtr&, ResponsePtr&)>;

namespace asio = boost::asio;
using Tcp = boost::asio::ip::tcp;

class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(const std::shared_ptr<IOCtx>& io_ptr,
               const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr,
               const std::shared_ptr<Dispatcher>& dispatcher_ptr)
        : io_ptr_(io_ptr),
          socket_strand_(asio::make_strand(*io_ptr)),
          socket_(socket_strand_),
          mgr_strand_(asio::make_strand(*io_ptr)),
          timer_(mgr_strand_),
          logger_ptr_(logger_ptr),
          dispatcher_ptr_(dispatcher_ptr)
    {}

    ~Connection() = default;

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void Initialize(const std::shared_ptr<ConnectionOptions>& options_ptr)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, ConnectionState::kInit) == ConnectionState::kPreInit,
                   "Method can only be called when state is 'PreInit'");

        options_ptr_ = options_ptr;
        nghttp2_session_.InitSession(options_ptr->http2_settings);
    }

    void Start()
    {
        MW_REQUIRE(std::atomic_exchange(&state_, ConnectionState::kStart) == ConnectionState::kInit,
                   "Method can only be called when state is 'Init'");

        remote_addr_ = ibmw::common::util::SSToString(socket_.remote_endpoint());

        auto self = this->shared_from_this();

        asio::co_spawn(
            socket_strand_,
            [this, self]() -> Awaitable<void> {
                try {
                    while (state_.load() == ConnectionState::kStart && !close_connect_flag_) {
                        co_await ReceiveFromRemote();

                        auto full_request_list = nghttp2_session_.GetFullRequestList();
                        if (full_request_list.empty()) {
                            co_await SendToRemote(); // Send some http2 data to client
                            continue;
                        }

                        tick_has_data_ = true;

                        for (auto&& req_ptr_ref : full_request_list) {
                            auto req_ptr = std::move(req_ptr_ref);
                            auto url = req_ptr->GetUrl();
                            const auto& handle = dispatcher_ptr_->GetHttpHandle(url.path);

                            auto rsp_ptr = std::make_shared<Response>();
                            rsp_ptr->SetStreamId(req_ptr->GetStreamId());
                            rsp_ptr->AddHeader("content-type", "application/grpc");

                            if (!handle) {
                                MW_WARN("Unregistered URL: {}", url.path);
                                rsp_ptr->SetHttpStatus(http2::HttpStatus::kNotFound);
                                rsp_ptr->Write("Not Found");
                                nghttp2_session_.SubmitResponse(rsp_ptr);
                                co_await SendToRemote();
                                continue;
                            }

                            req_ptr->SetHeader(http2::kRemoteEndpointKey, remote_addr_); // To trace the request

                            asio::co_spawn(
                                io_ptr_->get_executor(),
                                [this, self, req_ptr = std::move(req_ptr), rsp_ptr = std::move(rsp_ptr),
                                 handle]() mutable -> Awaitable<void> {
                                    // Send request to thread pool
                                    co_await asio::post(
                                        asio::bind_executor(io_ptr_->get_executor(), asio::use_awaitable));
                                    bool failed = false;
                                    try {
                                        co_await handle(req_ptr, rsp_ptr);
                                    } catch (const std::exception& e) {
                                        MW_WARN("Http handle failed, remote addr {}, exception info: {}", RemoteAddr(),
                                                e.what());
                                        failed = true;
                                    } catch (...) {
                                        MW_WARN("Http handle failed, remote addr {}, unknown exception.", RemoteAddr());
                                        failed = true;
                                    }
                                    if (failed) {
                                        // Answer (headers, no message, status trailer) instead of
                                        // leaving the stream open until the connection closes; a
                                        // partly written response is dropped.
                                        rsp_ptr = std::make_shared<Response>(0);
                                        rsp_ptr->SetStreamId(req_ptr->GetStreamId());
                                        rsp_ptr->AddHeader("content-type", "application/grpc");
                                        rsp_ptr->AddTrailer("grpc-status", "13"); // INTERNAL
                                    }

                                    // Submit response to http2 session in socket_strand_
                                    co_await asio::post(asio::bind_executor(socket_strand_, asio::use_awaitable));
                                    nghttp2_session_.SubmitResponse(rsp_ptr);
                                    co_await SendToRemote();
                                },
                                asio::detached);
                        }
                        full_request_list.clear();
                    }
                } catch (const std::exception& e) {
                    MW_TRACE("Http svr session get exception and exit, remote addr {}, exception info: {}",
                             RemoteAddr(), e.what());
                }

                Shutdown();

                co_return;
            },
            asio::detached);

        asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                try {
                    while (state_.load() == ConnectionState::kStart) {
                        timer_.expires_after(options_ptr_->max_no_data_duration);
                        co_await timer_.async_wait(asio::use_awaitable);

                        if (!tick_has_data_) {
                            MW_TRACE("Http svr session exit due to timeout ({} ms), remote addr {}",
                                     std::chrono::duration_cast<std::chrono::milliseconds>(
                                         options_ptr_->max_no_data_duration)
                                         .count(),
                                     RemoteAddr());
                            close_connect_flag_ = true;
                            break;
                        }
                        tick_has_data_ = false;
                    }
                } catch (const std::exception& e) {
                    MW_TRACE("Http svr session mgr get exception and exit, remote addr {}, exception info: {}",
                             RemoteAddr(), e.what());
                }

                Shutdown();

                co_return;
            },
            asio::detached);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, ConnectionState::kShutdown) == ConnectionState::kShutdown) {
            return;
        }

        auto self = this->shared_from_this();
        asio::dispatch(socket_strand_, [this, self]() {
            try {
                close_connect_flag_ = true;
                socket_.shutdown(Tcp::socket::shutdown_both);
                socket_.cancel();
                socket_.close();
            } catch (const std::exception& e) {
                MW_TRACE("Http svr session shutdown failed, remote addr {}, exception info: {}", RemoteAddr(),
                         e.what());
            }
        });

        asio::dispatch(mgr_strand_, [this, self]() {
            try {
                timer_.cancel();
            } catch (const std::exception& e) {
                MW_TRACE("Http svr session mgr shutdown failed, remote addr {}, exception info: {}", RemoteAddr(),
                         e.what());
            }
        });
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const noexcept { return *logger_ptr_; }

    std::string_view RemoteAddr() const noexcept { return remote_addr_; }

    Tcp::socket& Socket() noexcept { return socket_; }

    bool IsRunning() const noexcept { return state_.load() == ConnectionState::kStart; }

private:
    static constexpr size_t READ_BUFFER_SIZE = 65536;
    static constexpr size_t SEND_BUFFER_CAPACITY = 8192;

    Awaitable<void> ReceiveFromRemote()
    {
        std::array<uint8_t, READ_BUFFER_SIZE> buffer;
        auto nread = co_await socket_.async_read_some(asio::buffer(buffer), asio::use_awaitable);

#ifndef NDEBUG
        // The dump is only built when trace is enabled, and only for the first bytes.
        MW_TRACE("Http svr session get data, remote addr {}, {} bytes:\n{}", RemoteAddr(), nread,
                 FormatRecvDump(buffer.data(), nread));
#endif

        auto recv_ok =
            nghttp2_session_.ParseRecvMessage(std::string_view(reinterpret_cast<char*>(buffer.data()), nread));
        if (recv_ok != 0) {
            MW_ERROR("Http svr session parse recv response failed, remote addr {}, parse failed", RemoteAddr());
            throw std::runtime_error("Http svr session parse recv response failed");
        }
    }

    Awaitable<void> SendToRemote()
    {
        http2::SimpleBuffer send_buffer(SEND_BUFFER_CAPACITY);
        auto send_ok = nghttp2_session_.GetSendMessage(send_buffer);
        if (send_ok != 0) {
            MW_ERROR("Http svr session serialize send response failed, remote addr {}, send failed", RemoteAddr());
            throw std::runtime_error("Http svr session serialize send response failed");
        }
        if (!send_buffer.Empty()) {
            co_await asio::async_write(socket_, asio::buffer(send_buffer.GetStringView()), asio::use_awaitable);
        }
    }

private:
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

    std::shared_ptr<Dispatcher> dispatcher_ptr_;

    std::shared_ptr<ConnectionOptions> options_ptr_;
    std::atomic<ConnectionState> state_ = ConnectionState::kPreInit;

    std::string remote_addr_;
    std::atomic<bool> tick_has_data_ = false;
    std::atomic<bool> close_connect_flag_ = false;

    http2::ServerSession nghttp2_session_;
};

} // namespace ibmw::extensions::grpc_extension::server
