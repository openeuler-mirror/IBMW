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

#include <boost/asio.hpp>

#include "grpc_ext/client/client.h"
#include "grpc_ext/client/options.h"
#include "base/log_util.h"

namespace ibmw::extensions::grpc_extension::client {

using IOCtx = boost::asio::io_context;
using Strand = boost::asio::strand<boost::asio::io_context::executor_type>;

template <class T>
using Awaitable = boost::asio::awaitable<T>;

class AsioHttp2ClientPool : public std::enable_shared_from_this<AsioHttp2ClientPool> {
public:
    explicit AsioHttp2ClientPool(const std::shared_ptr<IOCtx>& io_ptr)
        : io_ptr_(io_ptr),
          mgr_strand_(boost::asio::make_strand(*io_ptr_)),
          logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>())
    {}

    ~AsioHttp2ClientPool() = default;

    AsioHttp2ClientPool(const AsioHttp2ClientPool&) = delete;
    AsioHttp2ClientPool& operator=(const AsioHttp2ClientPool&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr)
    {
        MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

        logger_ptr_ = logger_ptr;
    }

    void Initialize(const ClientPoolOptions& options)
    {
        MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
                   "Method can only be called when state is 'PreInit'.");

        options_ = ClientPoolOptions::Verify(options);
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

    Awaitable<std::shared_ptr<AsioHttp2Client>> GetClient(const ClientOptions& client_options)
    {
        return boost::asio::co_spawn(
            mgr_strand_,
            [this, client_options]() -> Awaitable<std::shared_ptr<AsioHttp2Client>> {
                if (state_.load() != State::kStart) [[unlikely]] {
                    MW_WARN("Method can only be called when state is 'Start'.");
                    co_return std::shared_ptr<AsioHttp2Client>();
                }

                // The separator keeps host "10.0.0.1" service "23" apart from "10.0.0.12" "3".
                auto client_key = client_options.host + '\n' + client_options.service;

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

                    MW_REQUIRE(client_map_.size() < options_.max_client_num, "Client pool is full.");
                }

                auto client_ptr = std::make_shared<AsioHttp2Client>(io_ptr_);
                client_ptr->SetLogger(logger_ptr_);
                client_ptr->Initialize(client_options);
                client_ptr->Start();
                client_map_.emplace(client_key, client_ptr);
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

    std::shared_ptr<IOCtx> io_ptr_;
    Strand mgr_strand_;

    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    ClientPoolOptions options_;

    std::atomic<State> state_ = State::kPreInit;

    // Client map, the key is the client's host and service
    std::unordered_map<std::string, std::shared_ptr<AsioHttp2Client>> client_map_;
};

} // namespace ibmw::extensions::grpc_extension::client
