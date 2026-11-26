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
#include <string>
#include <vector>
#include <boost/asio/ip/tcp.hpp>

namespace ibmw::discovery {
// Isolate blocking system name resolution from the unloadable discovery DSO.
std::vector<boost::asio::ip::tcp::endpoint> ResolveHttpEndpoints(const std::string& host, const std::string& port,
                                                                 std::chrono::steady_clock::time_point deadline);
} // namespace ibmw::discovery
