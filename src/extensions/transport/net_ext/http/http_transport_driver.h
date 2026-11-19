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

#include "engine/transport/transport_driver.h"
#include "engine/transport/transport_driver_tools.h"
#include "net_base/asio_http_cli.h"
#include "net_base/asio_http_svr.h"

namespace ibmw::extensions::net_extension {

class HttpTransportDriver : public runtime::core::transport::TransportDriver {
public:
    struct Options {
        struct PubTopicOptions {
            std::string topic_name;
            std::vector<std::string> server_url_list;
        };

        std::vector<PubTopicOptions> pub_topics_options;

        struct SubTopicOptions {
            std::string topic_name;
        };

        std::vector<SubTopicOptions> sub_topics_options;
    };

public:
    HttpTransportDriver(const std::shared_ptr<boost::asio::io_context>& ioPtr,
                        const std::shared_ptr<ibmw::common::net::AsioHttpClientPool>& httpCliPoolPtr,
                        const std::shared_ptr<ibmw::common::net::AsioHttpServer>& httpSvrPtr)
        : io_ptr_(ioPtr), http_cli_pool_ptr_(httpCliPoolPtr), http_svr_ptr_(httpSvrPtr)
    {}

    ~HttpTransportDriver() override = default;

    std::string_view Name() const noexcept override { return "http"; }
    IBMW_DECLARE_DRIVER_SLOT("ibmw.transport.http")

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    void SetTransportCatalog(const runtime::core::transport::TransportCatalog* transportCatalogPtr) noexcept override
    {
        transport_catalog_ptr_ = transportCatalogPtr;
    }

    bool RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept override;
    bool OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept override;
    void Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept override;

private:
    // Delivers one message received as an http request.
    boost::asio::awaitable<ibmw::common::net::AsioHttpServer::HttpHandleStatus> HandleMessageRequest(
        ibmw::runtime::core::transport::MessageHandlerTool& msgHandlerTool,
        const boost::beast::http::request<boost::beast::http::dynamic_body>& req,
        boost::beast::http::response<boost::beast::http::dynamic_body>& rsp);

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

    Options options_;
    std::atomic<State> state_ = State::kPreInit;

    const runtime::core::transport::TransportCatalog* transport_catalog_ptr_ = nullptr;

    std::shared_ptr<boost::asio::io_context> io_ptr_;
    std::shared_ptr<ibmw::common::net::AsioHttpClientPool> http_cli_pool_ptr_;
    std::shared_ptr<ibmw::common::net::AsioHttpServer> http_svr_ptr_;

    std::unordered_map<std::string, std::unique_ptr<ibmw::runtime::core::transport::MessageHandlerTool>>
        http_message_handler_map_;

    struct PubCfgInfo {
        std::vector<ibmw::common::util::Url<std::string>> server_url_st_vec;
    };
    std::unordered_map<std::string_view, PubCfgInfo> pub_cfg_info_map_;
};

} // namespace ibmw::extensions::net_extension
