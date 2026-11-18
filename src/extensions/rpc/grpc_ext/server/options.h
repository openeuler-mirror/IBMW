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

#include <algorithm>
#include <chrono>

#include <boost/asio.hpp>

#include "grpc_ext/http2/session.h"

namespace ibmw::extensions::grpc_extension::server {

using Tcp = boost::asio::ip::tcp;

struct ServerOptions {
  static constexpr std::chrono::milliseconds MIN_MGR_TIMER_DT{100};
  static constexpr std::chrono::seconds MIN_NO_DATA_DURATION{10};

  Tcp::endpoint ep = Tcp::endpoint{boost::asio::ip::address_v4(), 50050};

  size_t max_connection_num = 1024;

  std::chrono::nanoseconds mgr_timer_dt = std::chrono::seconds(5);

  std::chrono::nanoseconds max_no_data_duration = std::chrono::seconds(60);

  static ServerOptions Verify(const ServerOptions& verify_options) {
    ServerOptions options(verify_options);

    options.max_connection_num = std::clamp<size_t>(options.max_connection_num,
                                                    1,
                                                    Tcp::acceptor::max_listen_connections);

    options.mgr_timer_dt = std::max<std::chrono::nanoseconds>(options.mgr_timer_dt,
                                                              MIN_MGR_TIMER_DT);

    options.max_no_data_duration = std::max<std::chrono::nanoseconds>(options.max_no_data_duration,
                                                                      MIN_NO_DATA_DURATION);

    return options;
  }

  http2::Session::Http2Settings http2_settings;
};

struct ConnectionOptions {
  explicit ConnectionOptions(const ServerOptions& options)
      : max_no_data_duration(options.max_no_data_duration),
        http2_settings(options.http2_settings) {}

  std::chrono::nanoseconds max_no_data_duration;
  http2::Session::Http2Settings http2_settings;
};

}  // namespace ibmw::extensions::grpc_extension::server
