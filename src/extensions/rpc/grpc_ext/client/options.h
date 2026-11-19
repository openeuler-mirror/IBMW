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
#include <string>

#include "grpc_ext/http2/session.h"

namespace ibmw::extensions::grpc_extension::client {

struct ClientOptions {
    std::string host;
    std::string service;
    std::chrono::nanoseconds max_no_data_duration = std::chrono::seconds(60);
    size_t max_connection_num = 10;
    http2::Session::Http2Settings http2_settings;

    static ClientOptions Verify(const ClientOptions& verify_options)
    {
        ClientOptions options(verify_options);

        options.max_connection_num = std::max<size_t>(options.max_connection_num, 1);

        return options;
    }
};

struct ConnectionOptions {
    explicit ConnectionOptions(const ClientOptions& options)
        : host(options.host),
          service(options.service),
          max_no_data_duration(options.max_no_data_duration),
          http2_settings(options.http2_settings)
    {}

    std::string host;
    std::string service;
    std::chrono::nanoseconds max_no_data_duration;
    http2::Session::Http2Settings http2_settings;
};

struct ClientPoolOptions {
    static constexpr size_t MIN_CLIENT_NUM = 10;

    size_t max_client_num = 1000;

    static ClientPoolOptions Verify(const ClientPoolOptions& verify_options)
    {
        ClientPoolOptions options(verify_options);

        options.max_client_num = std::max<size_t>(options.max_client_num, MIN_CLIENT_NUM);

        return options;
    }
};

} // namespace ibmw::extensions::grpc_extension::client
