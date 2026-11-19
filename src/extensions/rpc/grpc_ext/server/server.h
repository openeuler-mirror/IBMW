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
#include <list>
#include <memory>
#include <string_view>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include "grpc_ext/server/connection.h"
#include "grpc_ext/server/options.h"
#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::extensions::grpc_extension::server {

class AsioHttp2Server : public std::enable_shared_from_this<AsioHttp2Server> {
public:
    explicit AsioHttp2Server(const std::shared_ptr<IOCtx>& io_ptr)
        : io_ptr_(io_ptr),
          mgr_strand_(boost::asio::make_strand(*io_ptr)),
          acceptor_(mgr_strand_),
          acceptor_timer_(mgr_strand_),
          mgr_timer_(mgr_strand_),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()),
          dispatcher_ptr_(std::make_shared<Dispatcher>())
    {}

    ~AsioHttp2Server() = default;

    AsioHttp2Server(const AsioHttp2Server&) = delete;
    AsioHttp2Server& operator=(const AsioHttp2Server&) = delete;

    const ibmw::common::util::LoggerWrapper& GetLogger() const noexcept { return *logger_ptr_; }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = logger_ptr;
    }

    void RegisterHttpHandleFunc(std::string_view pattern, HttpHandle handle)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        dispatcher_ptr_->RegisterHttpHandle(pattern, std::move(handle));
    }

    void Initialize(const ServerOptions& options)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = ServerOptions::Verify(options);
        connection_options_ptr_ = std::make_shared<ConnectionOptions>(options_);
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
            MW_THROW("Grpc svr failed to listen on {}: {}.", ibmw::common::util::SSToString(options_.ep), ec.message());
        }

        MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
                   "Method can only be called when state is 'Init'.");

        auto self = this->shared_from_this();
        boost::asio::co_spawn(
            mgr_strand_,
            [this, self]() -> Awaitable<void> {
                while (state_.load() == State::kStart) {
                    bool accept_failed = false;
                    try {
                        if (connection_ptr_list_.size() >= options_.max_connection_num) {
                            acceptor_timer_.expires_after(options_.mgr_timer_dt);
                            co_await acceptor_timer_.async_wait(boost::asio::use_awaitable);
                            continue;
                        }

                        auto connection_ptr = std::make_shared<Connection>(io_ptr_, logger_ptr_, dispatcher_ptr_);
                        connection_ptr->Initialize(connection_options_ptr_);

                        co_await acceptor_.async_accept(connection_ptr->Socket(), boost::asio::use_awaitable);
                        MW_TRACE("Http svr accept a new connection, remote addr is {}",
                                 ibmw::common::util::SSToString(connection_ptr->Socket().remote_endpoint()));
                        connection_ptr->Start();

                        connection_ptr_list_.emplace_back(connection_ptr);
                    } catch (const std::exception& e) {
                        MW_WARN("Http svr accept connection get exception and exit, exception info: {}", e.what());
                        accept_failed = true;
                    }

                    // Back off after a failed accept (e.g. EMFILE) instead of spinning
                    // on the same error.
                    if (accept_failed && state_.load() == State::kStart) {
                        try {
                            acceptor_timer_.expires_after(kAcceptRetryDelay);
                            co_await acceptor_timer_.async_wait(boost::asio::use_awaitable);
                        } catch (const std::exception&) {
                        }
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

                        for (auto itr = connection_ptr_list_.begin(); itr != connection_ptr_list_.end();) {
                            if ((*itr)->IsRunning()) {
                                ++itr;
                            } else {
                                connection_ptr_list_.erase(itr++);
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_WARN("Http svr timer get exception and exit, exception info: {}", e.what());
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
            try {
                acceptor_.close();
            } catch (const std::exception& e) {
                MW_TRACE("Http svr shutdown failed, exception info: {}", e.what());
            }
        });

        boost::asio::dispatch(mgr_strand_, [this, self]() {
            try {
                acceptor_timer_.cancel();
                mgr_timer_.cancel();
                acceptor_.cancel();
                acceptor_.close();
                acceptor_.release();
            } catch (const std::exception& e) {
                MW_TRACE("Http svr mgr shutdown failed, exception info: {}", e.what());
            }

            // connection_ptr_list_ is only touched on mgr_strand_.
            for (auto& connection_ptr : connection_ptr_list_) {
                connection_ptr->Shutdown();
            }

            connection_ptr_list_.clear();
        });
    }

private:
    static constexpr std::chrono::milliseconds kAcceptRetryDelay{100};

private:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    std::shared_ptr<IOCtx> io_ptr_;
    Strand mgr_strand_;
    Tcp::acceptor acceptor_;
    Timer acceptor_timer_;
    Timer mgr_timer_;

    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    std::shared_ptr<Dispatcher> dispatcher_ptr_;
    ServerOptions options_;

    std::atomic<State> state_ = State::kPreInit;

    std::shared_ptr<ConnectionOptions> connection_options_ptr_;
    std::list<std::shared_ptr<Connection>> connection_ptr_list_;
};

} // namespace ibmw::extensions::grpc_extension::server
