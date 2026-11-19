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
#include "net_base/asio_udp_cli.h"
#include "net_base/asio_udp_svr.h"
#include "net_ext/msg_handle_catalog.h"

namespace ibmw::extensions::net_extension {

class UdpTransportDriver : public runtime::core::transport::TransportDriver {
public:
    using UdpMsgHandleCatalog = MsgHandleCatalog<boost::asio::ip::udp::endpoint>;

    struct Options {
        struct PubTopicOptions {
            std::string topic_name;
            std::vector<std::string> server_url_list;
        };

        std::vector<PubTopicOptions> pub_topics_options;
    };

public:
    UdpTransportDriver(const std::shared_ptr<boost::asio::io_context>& ioPtr,
                       const std::shared_ptr<ibmw::common::net::AsioUdpClientPool>& udpCliPoolPtr,
                       const std::shared_ptr<ibmw::common::net::AsioUdpServer>& udpSvrPtr,
                       const std::shared_ptr<UdpMsgHandleCatalog>& msgHandleCatalogPtr)
        : io_ptr_(ioPtr),
          udp_cli_pool_ptr_(udpCliPoolPtr),
          udp_svr_ptr_(udpSvrPtr),
          msg_handle_catalog_ptr_(msgHandleCatalogPtr)
    {}

    ~UdpTransportDriver() override = default;

    std::string_view Name() const noexcept override { return "udp"; }
    IBMW_DECLARE_DRIVER_SLOT("ibmw.transport.udp")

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
    std::shared_ptr<ibmw::common::net::AsioUdpClientPool> udp_cli_pool_ptr_;
    std::shared_ptr<ibmw::common::net::AsioUdpServer> udp_svr_ptr_;
    std::shared_ptr<UdpMsgHandleCatalog> msg_handle_catalog_ptr_;

    std::unordered_map<std::string, std::unique_ptr<ibmw::runtime::core::transport::MessageHandlerTool>>
        udp_message_handler_map_;

    struct PubCfgInfo {
        std::vector<boost::asio::ip::udp::endpoint> server_ep_vec;
    };
    std::unordered_map<std::string_view, PubCfgInfo> pub_cfg_info_map_;
};

} // namespace ibmw::extensions::net_extension
