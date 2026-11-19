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

#include <chrono>
#include <cstdint>
#include <string_view>

#include "engine/service/service_driver.h"
#include "engine/discovery/service_discovery_protocol.h"
#include "net_base/asio_http_cli.h"
#include "net_base/asio_http_svr.h"

namespace ibmw::extensions::net_extension {

class HttpRpcDriver : public runtime::core::service::ServiceDriver {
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

        // Origins allowed to call the services from a browser; "*" allows any.
        // Empty (default): no CORS headers are sent.
        std::vector<std::string> cors_allow_origins;
    };

public:
    HttpRpcDriver(const std::shared_ptr<boost::asio::io_context>& ioPtr,
                  const std::shared_ptr<ibmw::common::net::AsioHttpClientPool>& httpCliPoolPtr,
                  const std::shared_ptr<ibmw::common::net::AsioHttpServer>& httpSvrPtr)
        : io_ptr_(ioPtr), http_cli_pool_ptr_(httpCliPoolPtr), http_svr_ptr_(httpSvrPtr)
    {}

    ~HttpRpcDriver() override = default;

    // A failed call is answered with HTTP 500 and its RPC status in this header;
    // clients that do not know the header still see the 500.
    static constexpr std::string_view kRpcStatusHeader = "ibmw-rpc_status";

    // RPC status for a non-200 answer: the status header if present, else
    // derived from the HTTP status code.
    static uint32_t RpcStatusFromHttp(unsigned httpStatus, std::string_view rpcStatusHeader) noexcept;

    std::string_view Name() const noexcept override { return "http"; }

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
    // Sets Access-Control-Allow-Origin if the request origin is allowed.
    bool SetCorsAllowOrigin(const boost::beast::http::request<boost::beast::http::dynamic_body>& req,
                            boost::beast::http::response<boost::beast::http::dynamic_body>& rsp) const;

    // Answers one rpc request of a registered service.
    boost::asio::awaitable<ibmw::common::net::AsioHttpServer::HttpHandleStatus> HandleServiceRequest(
        const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
        const boost::beast::http::request<boost::beast::http::dynamic_body>& req,
        boost::beast::http::response<boost::beast::http::dynamic_body>& rsp, std::chrono::nanoseconds timeout);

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

    std::unordered_map<std::string_view, std::string_view> client_server_url_map_;

    std::shared_ptr<boost::asio::io_context> io_ptr_;
    std::shared_ptr<ibmw::common::net::AsioHttpClientPool> http_cli_pool_ptr_;
    std::shared_ptr<ibmw::common::net::AsioHttpServer> http_svr_ptr_;
};

} // namespace ibmw::extensions::net_extension
