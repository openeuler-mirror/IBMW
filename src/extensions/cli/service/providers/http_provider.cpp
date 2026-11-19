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

#include <utility>
#include "http_resolver.h"
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include "engine/discovery/service_discovery_protocol.h"

namespace ibmw::discovery {
namespace {
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;

constexpr unsigned HTTP_VERSION_1_1 = 11;

asio::awaitable<std::string> RequestHttpDirectory(bool& timedOut, std::chrono::steady_clock::time_point deadline,
                                                  beast::tcp_stream& stream,
                                                  const std::vector<asio::ip::tcp::endpoint>& endpoints,
                                                  const service_protocol::ServerAddress& address)
{
    // The timer may already have fired before the coroutine starts. Do not
    // open a new socket after its one-shot cancellation has been consumed.
    if (timedOut || std::chrono::steady_clock::now() >= deadline) {
        timedOut = true;
        throw std::runtime_error("HTTP service discovery timed out.");
    }
    co_await stream.async_connect(endpoints, asio::use_awaitable);
    http::request<http::empty_body> request{http::verb::get, service_protocol::kHttpPath, HTTP_VERSION_1_1};
    request.set(
        http::field::host,
        (address.host.find(':') == std::string::npos ? address.host : '[' + address.host + ']') + ':' + address.port);
    request.set(http::field::accept, "application/json");
    co_await http::async_write(stream, request, asio::use_awaitable);
    beast::flat_buffer buffer;
    http::response_parser<http::string_body> parser;
    parser.body_limit(service_protocol::kMaxSnapshotBytes);
    co_await http::async_read(stream, buffer, parser, asio::use_awaitable);
    auto response = parser.release();
    if (response.result() != http::status::ok) {
        throw std::runtime_error("HTTP service directory returned " + std::to_string(response.result_int()) +
                                 "; the target must run an IBMW runtime with service discovery enabled.");
    }
    co_return std::move(response.body());
}

class Provider final : public ServiceDiscoveryProvider {
public:
    ServiceDiscoverySnapshot Query(const ServiceDiscoveryOptions& options,
                                   std::chrono::steady_clock::time_point deadline) override
    {
        const auto address = service_protocol::ParseServerAddress(options.endpoint, "http");
        const auto endpoints = ResolveHttpEndpoints(address.host, address.port, deadline);
        asio::io_context io;
        beast::tcp_stream stream(io);
        asio::steady_timer timer(io, deadline);
        bool timedOut = false;
        timer.async_wait([&timedOut, &stream](boost::system::error_code error) {
            if (error) {
                return;
            }
            timedOut = true;
            stream.socket().close(error);
        });
        std::string payload;
        std::exception_ptr failure;
        asio::co_spawn(io, RequestHttpDirectory(timedOut, deadline, stream, endpoints, address),
                       [&failure, &payload, &timer, &stream](std::exception_ptr error, std::string value) {
                           failure = error;
                           payload = std::move(value);
                           timer.cancel();
                           boost::system::error_code ignored;
                           stream.socket().close(ignored);
                       });
        io.run();
        if (timedOut) {
            throw std::runtime_error("HTTP service discovery timed out.");
        }
        if (failure) {
            std::rethrow_exception(failure);
        }
        return service_protocol::Decode(payload, DescribeSource(options));
    }
};
} // namespace
} // namespace ibmw::discovery

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw::discovery::ServiceDiscoveryPluginV1 IbmwServiceDiscoveryEntryV1()
{
    using namespace ibmw::discovery;
    return {.backend = ServiceDiscoveryBackend::kHttp,
            .create = [] { return static_cast<ServiceDiscoveryProvider*>(new Provider); },
            .destroy = [](ServiceDiscoveryProvider* provider) noexcept { delete provider; }};
}
