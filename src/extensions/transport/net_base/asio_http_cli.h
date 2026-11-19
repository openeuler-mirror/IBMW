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
#include <functional>
#include <list>
#include <memory>
#include <unordered_map>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::common::net {

class AsioHttpClient : public std::enable_shared_from_this<AsioHttpClient> {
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

    struct Options {
        /// Server domain name or IP address
        std::string host;

        /// Service (such as HTTP, FTP) or port number
        std::string service;

        /// Maximum time without data
        std::chrono::nanoseconds max_no_data_duration = std::chrono::seconds(60);

        /// Maximum number of connections
        size_t max_session_num = 1000;

        static Options Verify(const Options& verify_options)
        {
            Options options(verify_options);

            if (options.max_session_num < 1) {
                options.max_session_num = 1;
            }

            return options;
        }
    };

    explicit AsioHttpClient(const std::shared_ptr<IOCtx>& io_ptr)
        : io_ptr_(io_ptr),
          mgr_strand_(boost::asio::make_strand(*io_ptr_)),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>())
    {}

    ~AsioHttpClient() = default;

    AsioHttpClient(const AsioHttpClient&) = delete;
    AsioHttpClient& operator=(const AsioHttpClient&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = logger_ptr;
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
        MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
                   "Method can only be called when state is 'Init'.");
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
            return;
        }

        auto self = shared_from_this();
        boost::asio::dispatch(mgr_strand_, [this, self]() {
            for (auto& session_ptr : session_ptr_list_) {
                session_ptr->Shutdown();
            }

            session_ptr_list_.clear();
        });
    }

    template <typename ReqBodyType = boost::beast::http::string_body,
              typename RspBodyType = boost::beast::http::string_body>
    Awaitable<Response<RspBodyType>> HttpSendRecvCo(const Request<ReqBodyType>& req,
                                                    std::chrono::nanoseconds timeout = std::chrono::seconds(5))
    {
        return boost::asio::co_spawn(
            mgr_strand_,
            [this, &req, timeout]() -> Awaitable<Response<RspBodyType>> {
                MW_CHECK_WARN_THROW(state_.load() == State::kStart, "Http cli is closed, will not send request.");

                // Find an available session, if not create a new one. Also clean up the expired sessions
                std::shared_ptr<Session> session_ptr;

                for (auto itr = session_ptr_list_.begin(); itr != session_ptr_list_.end();) {
                    if ((*itr)->IsRunning()) {
                        if ((*itr)->CheckIdleAndUse()) {
                            session_ptr = *itr;
                            break;
                        }
                        ++itr;
                    } else {
                        session_ptr_list_.erase(itr++);
                    }
                }

                if (!session_ptr) {
                    MW_REQUIRE(session_ptr_list_.size() < options_.max_session_num,
                               "Http client session num reach the upper limit.");

                    session_ptr = std::make_shared<Session>(io_ptr_, logger_ptr_);
                    session_ptr->Initialize(session_options_ptr_);
                    session_ptr->Start();

                    session_ptr_list_.emplace_back(session_ptr);
                }

                co_return co_await session_ptr->HttpSendRecvCo<ReqBodyType, RspBodyType>(req, timeout);
            },
            boost::asio::use_awaitable);
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    bool IsRunning() const { return state_.load() == State::kStart; }

private:
    struct SessionOptions {
        explicit SessionOptions(const Options& options)
            : host(options.host), service(options.service), max_no_data_duration(options.max_no_data_duration)
        {}

        std::string host;
        std::string service;
        std::chrono::nanoseconds max_no_data_duration;
    };

    class Session : public std::enable_shared_from_this<Session> {
    public:
        Session(const std::shared_ptr<IOCtx>& io_ptr,
                const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr)
            : io_ptr_(io_ptr),
              session_mgr_strand_(boost::asio::make_strand(*io_ptr)),
              timer_(session_mgr_strand_),
              session_socket_strand_(boost::asio::make_strand(*io_ptr)),
              stream_(session_socket_strand_),
              logger_ptr_(logger_ptr)
        {}

        ~Session() = default;

        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        void Initialize(const std::shared_ptr<const SessionOptions>& session_options_ptr)
        {
            MW_REQUIRE(std::atomic_exchange(&state_, SessionState::kInit) == SessionState::kPreInit,
                       "Method can only be called when state is 'PreInit'.");

            session_options_ptr_ = session_options_ptr;
        }

        void Start()
        {
            MW_REQUIRE(std::atomic_exchange(&state_, SessionState::kStart) == SessionState::kInit,
                       "Method can only be called when state is 'Init'.");

            auto self = shared_from_this();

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
                                MW_TRACE("Http cli session exit due to timeout({} ms), remote addr {}.",
                                         std::chrono::duration_cast<std::chrono::milliseconds>(
                                             session_options_ptr_->max_no_data_duration)
                                             .count(),
                                         RemoteAddr());
                                break;
                            }
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Http cli session timer get exception and exit, remote addr {}, exception info: {}",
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
                constexpr uint32_t STOP_STEP_SHUTDOWN_SOCKET = 1;
                constexpr uint32_t STOP_STEP_CANCEL_SOCKET = 2;
                constexpr uint32_t STOP_STEP_CLOSE_SOCKET = 3;
                constexpr uint32_t STOP_STEP_CANCEL_STREAM = 4;
                constexpr uint32_t STOP_STEP_CLOSE_STREAM = 5;
                constexpr uint32_t STOP_STEP_RELEASE_SOCKET = 6;
                uint32_t stop_step = STOP_STEP_SHUTDOWN_SOCKET;
                while (stop_step) {
                    try {
                        switch (stop_step) {
                            case STOP_STEP_SHUTDOWN_SOCKET:
                                stream_.socket().shutdown(Tcp::socket::shutdown_both);
                                ++stop_step;
                            case STOP_STEP_CANCEL_SOCKET:
                                stream_.socket().cancel();
                                ++stop_step;
                            case STOP_STEP_CLOSE_SOCKET:
                                stream_.socket().close();
                                ++stop_step;
                            case STOP_STEP_CANCEL_STREAM:
                                stream_.cancel();
                                ++stop_step;
                            case STOP_STEP_CLOSE_STREAM:
                                stream_.close();
                                ++stop_step;
                            case STOP_STEP_RELEASE_SOCKET:
                                stream_.release_socket();
                                ++stop_step;
                            default:
                                stop_step = 0;
                                break;
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE("Http cli session stop get exception at step {}, remote addr {}, exception info: {}",
                                 stop_step, RemoteAddr(), e.what());
                        ++stop_step;
                    }
                }
            });

            boost::asio::dispatch(session_mgr_strand_, [this, self]() {
                uint32_t stop_step = 1;
                while (stop_step) {
                    try {
                        switch (stop_step) {
                            case 1:
                                timer_.cancel();
                                ++stop_step;
                            default:
                                stop_step = 0;
                                break;
                        }
                    } catch (const std::exception& e) {
                        MW_TRACE(
                            "Http cli session mgr stop get exception at step {}, remote addr {}, exception info: {}",
                            stop_step, RemoteAddr(), e.what());
                        ++stop_step;
                    }
                }
            });
        }

        template <typename ReqBodyType = boost::beast::http::string_body,
                  typename RspBodyType = boost::beast::http::string_body>
        Awaitable<Response<RspBodyType>> HttpSendRecvCo(const Request<ReqBodyType>& req,
                                                        std::chrono::nanoseconds timeout)
        {
            return boost::asio::co_spawn(
                session_socket_strand_,
                [this, &req, timeout]() -> Awaitable<Response<RspBodyType>> {
                    MW_CHECK_WARN_THROW(state_.load() == SessionState::kStart,
                                        "Http cli session is closed, will not send request.");

                    try {
                        namespace chrono = std::chrono;
                        namespace asio = boost::asio;
                        namespace http = boost::beast::http;

                        auto start_time_point = chrono::steady_clock::now();
                        chrono::nanoseconds cur_duration;

                        if (first_time_entry_) [[unlikely]] {
                            first_time_entry_ = false;

                            MW_TRACE("Http cli session create a new connect to {}:{}", session_options_ptr_->host,
                                     session_options_ptr_->service);

                            // resolve
                            asio::ip::tcp::resolver resolver(session_socket_strand_);
                            auto const dst = co_await resolver.async_resolve(
                                session_options_ptr_->host, session_options_ptr_->service, asio::use_awaitable);

                            // connect
                            cur_duration = chrono::steady_clock::now() - start_time_point;
                            MW_REQUIRE(cur_duration < timeout, "Timeout.");

                            stream_.expires_after(timeout - cur_duration);
                            co_await stream_.async_connect(dst, asio::use_awaitable);

                            remote_addr_ = ibmw::common::util::SSToString(stream_.socket().remote_endpoint());
                            MW_TRACE("Http cli session async connect, remote addr {}.", RemoteAddr());
                        }

                        // write
                        cur_duration = chrono::steady_clock::now() - start_time_point;
                        MW_REQUIRE(cur_duration < timeout, "Timeout.");

                        MW_TRACE("Http cli session async write, remote addr {}, timeout {}ms.", RemoteAddr(),
                                 chrono::duration_cast<chrono::milliseconds>(timeout - cur_duration).count());
                        stream_.expires_after(timeout - cur_duration);
                        size_t write_size = co_await http::async_write(stream_, req, asio::use_awaitable);
                        MW_TRACE("Http cli session write {} bytes to {}.", write_size, RemoteAddr());
                        tick_has_data_ = true;

                        // read
                        cur_duration = chrono::steady_clock::now() - start_time_point;
                        MW_REQUIRE(cur_duration < timeout, "Timeout.");

                        MW_TRACE("Http cli session async read, remote addr {}, timeout {}ms.", RemoteAddr(),
                                 chrono::duration_cast<chrono::milliseconds>(timeout - cur_duration).count());
                        stream_.expires_after(timeout - cur_duration);
                        http::response_parser<RspBodyType> rsp_parser;
                        rsp_parser.eager(true);
                        constexpr uint64_t MAX_RSP_BODY_SIZE = 1024 * 1024 * 16;
                        rsp_parser.body_limit(MAX_RSP_BODY_SIZE);
                        size_t read_size = co_await http::async_read(stream_, buffer_, rsp_parser, asio::use_awaitable);
                        MW_TRACE("Http cli session read {} bytes from {}.", read_size, RemoteAddr());
                        tick_has_data_ = true;
                        Response<RspBodyType> rsp = rsp_parser.release();

                        if (req.need_eof() || rsp.need_eof()) {
                            MW_TRACE("Http cli session close due to eof, remote addr {}.", RemoteAddr());
                            Shutdown();
                        }

                        idle_flag_ = true;

                        co_return rsp;

                    } catch (const std::exception& e) {
                        MW_WARN(
                            "Http cli session send recv co get exception and exit, remote addr {}, exception info: {}",
                            RemoteAddr(), e.what());
                    }

                    Shutdown();

                    MW_WARN_THROW("Http client session send & recv failed and exit.");
                },
                boost::asio::use_awaitable);
        }

        const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

        bool CheckIdleAndUse()
        {
            bool is_idle = std::atomic_exchange(&idle_flag_, false);
            if (!is_idle || state_ != SessionState::kStart) {
                return false;
            }
            return true;
        }

        std::string_view RemoteAddr() const { return remote_addr_; }

        bool IsRunning() const { return state_.load() == SessionState::kStart; }

    private:
        enum class SessionState : uint32_t {
            kPreInit,
            kInit,
            kStart,
            kShutdown,
        };

        // IO CTX
        std::shared_ptr<IOCtx> io_ptr_;
        Strand session_mgr_strand_;
        Timer timer_;
        Strand session_socket_strand_;
        boost::beast::tcp_stream stream_;

        // Log handle
        std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

        // Options
        std::shared_ptr<const SessionOptions> session_options_ptr_;

        // State
        std::atomic<SessionState> state_ = SessionState::kPreInit;

        // misc
        std::atomic_bool idle_flag_ = false;
        std::string remote_addr_;
        std::atomic_bool tick_has_data_ = false;
        boost::beast::flat_buffer buffer_;
        bool first_time_entry_ = true;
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
    Strand mgr_strand_;

    // Log handle
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    // Options
    Options options_;

    // State
    std::atomic<State> state_ = State::kPreInit;

    // Session management
    std::shared_ptr<const SessionOptions> session_options_ptr_;
    std::list<std::shared_ptr<Session>> session_ptr_list_;
};

class AsioHttpClientPool : public std::enable_shared_from_this<AsioHttpClientPool> {
public:
    using IOCtx = boost::asio::io_context;
    using Strand = boost::asio::strand<IOCtx::executor_type>;

    template <class T>
    using Awaitable = boost::asio::awaitable<T>;

    struct Options {
        /// Maximum number of clients
        size_t max_client_num = 1000;

        static constexpr size_t MIN_CLIENT_NUM = 10;

        static Options Verify(const Options& verify_options)
        {
            Options options(verify_options);

            if (options.max_client_num < MIN_CLIENT_NUM) {
                options.max_client_num = MIN_CLIENT_NUM;
            }

            return options;
        }
    };

    // Define ClientKey struct inside the AsioHttpClientPool class
    struct ClientKey {
        std::string host;
        std::string service;

        bool operator==(const ClientKey& rhs) const { return host == rhs.host && service == rhs.service; }

        // Custom hash function for ClientKey
        struct Hash {
            std::size_t operator()(const ClientKey& key) const
            {
                return std::hash<std::string>()(key.host) ^ (std::hash<std::string>()(key.service) << 1);
            }
        };
    };

    explicit AsioHttpClientPool(const std::shared_ptr<IOCtx>& io_ptr)
        : io_ptr_(io_ptr),
          mgr_strand_(boost::asio::make_strand(*io_ptr_)),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>())
    {}

    ~AsioHttpClientPool() = default;

    AsioHttpClientPool(const AsioHttpClientPool&) = delete;
    AsioHttpClientPool& operator=(const AsioHttpClientPool&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = logger_ptr;
    }

    void Initialize(const Options& options)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = Options::Verify(options);
    }

    void Start()
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
                   "Method can only be called when state is 'Init'.");
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
            return;
        }

        auto self = shared_from_this();
        boost::asio::dispatch(mgr_strand_, [this, self]() {
            for (auto& itr : client_map_) {
                itr.second->Shutdown();
            }

            client_map_.clear();
        });
    }

    /**
     * @brief Get http client
     * @note If the http client destination address is the same, the existing http client will be reused
     * @param options Http client options
     * @return http client
     */
    Awaitable<std::shared_ptr<AsioHttpClient>> GetClient(const AsioHttpClient::Options& client_options)
    {
        return boost::asio::co_spawn(
            mgr_strand_,
            [this, client_options]() -> Awaitable<std::shared_ptr<AsioHttpClient>> {
                if (state_.load() != State::kStart) [[unlikely]] {
                    MW_WARN("Http cli pool is closed, will not return cli instance.");
                    co_return std::shared_ptr<AsioHttpClient>();
                }

                ClientKey client_key{client_options.host, client_options.service};

                auto itr = client_map_.find(client_key);
                if (itr != client_map_.end()) {
                    if (itr->second->IsRunning()) {
                        co_return itr->second;
                    }
                    client_map_.erase(itr);
                }

                if (client_map_.size() >= options_.max_client_num) [[unlikely]] {
                    for (auto itr = client_map_.begin(); itr != client_map_.end();) {
                        if (itr->second->IsRunning()) {
                            ++itr;
                        } else {
                            client_map_.erase(itr++);
                        }
                    }

                    MW_CHECK_WARN_THROW(client_map_.size() < options_.max_client_num,
                                        "Http client num reach the upper limit.");
                }

                auto client_ptr = std::make_shared<AsioHttpClient>(io_ptr_);
                client_ptr->SetLogger(logger_ptr_);
                client_ptr->Initialize(client_options);
                client_ptr->Start();

                client_map_.emplace(std::move(client_key), client_ptr);
                co_return client_ptr;
            },
            boost::asio::use_awaitable);
    }

    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

private:
    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    // IO CTX
    std::shared_ptr<IOCtx> io_ptr_;
    Strand mgr_strand_;

    // Log handle
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    // Options
    Options options_;

    // State
    std::atomic<State> state_ = State::kPreInit;

    // Client management
    std::unordered_map<ClientKey, std::shared_ptr<AsioHttpClient>, ClientKey::Hash> client_map_;
};

} // namespace ibmw::common::net
