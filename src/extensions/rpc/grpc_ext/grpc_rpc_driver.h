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

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "boost/asio/io_context.hpp"
#include "engine/service/service_driver.h"
#include "engine/discovery/service_discovery_protocol.h"
#include "grpc_ext/client/client_pool.h"
#include "grpc_ext/server/server.h"

namespace ibmw::extensions::grpc_extension {

class GrpcRpcDriver : public runtime::core::service::ServiceDriver {
public:
    struct Options {
        struct ClientOptions {
            std::string func_name;
            std::string server_url;
        };
        std::vector<ClientOptions> clients_options;

        struct ServerOptions {
            std::string func_name;
        };
        std::vector<ServerOptions> servers_options;
    };

public:
    explicit GrpcRpcDriver(const std::shared_ptr<boost::asio::io_context>& ioPtr,
                           const std::shared_ptr<server::AsioHttp2Server>& http2SvrPtr,
                           const std::shared_ptr<client::AsioHttp2ClientPool>& http2CliPoolPtr)
        : io_ptr_(ioPtr), http2_svr_ptr_(http2SvrPtr), http2_cli_pool_ptr_(http2CliPoolPtr)
    {}

    ~GrpcRpcDriver() override = default;

    [[nodiscard]] std::string_view Name() const noexcept override { return "grpc"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    void SetServiceCatalog(const runtime::core::service::ServiceCatalog* serviceCatalogPtr) noexcept override
    {
        service_catalog_ptr_ = serviceCatalogPtr;
    }

    bool RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept override;
    bool RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept override;
    void Call(
        const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept override;

private:
    // Serves one grpc request for the service function.
    boost::asio::awaitable<void> HandleServerCall(const runtime::core::service::ServiceInfo& serviceInfo,
                                                  const runtime::core::service::ServiceFunc& serviceFunc,
                                                  const http2::RequestPtr& req, http2::ResponsePtr& rsp);

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    Options options_;
    std::shared_ptr<ibmw::discovery::service_protocol::Catalog> discovery_catalog_ =
        std::make_shared<ibmw::discovery::service_protocol::Catalog>();
    std::atomic<State> state_ = State::kPreInit;

    const runtime::core::service::ServiceCatalog* service_catalog_ptr_ = nullptr;

    // client
    std::unordered_map<std::string, std::string> client_server_url_map_;

    // server
    std::shared_ptr<boost::asio::io_context> io_ptr_;
    std::shared_ptr<server::AsioHttp2Server> http2_svr_ptr_;
    std::shared_ptr<client::AsioHttp2ClientPool> http2_cli_pool_ptr_;
};

} // namespace ibmw::extensions::grpc_extension
