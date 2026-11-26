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

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

#include <example_interfaces/action/fibonacci.hpp>

#include "countdown_action_server_binding.h"
#include "cpp/action/action_server_node.h"

namespace {

constexpr std::chrono::milliseconds STOP_POLL_INTERVAL{200};

using FibonacciWireAction = example_interfaces::action::Fibonacci;
using Traits = ibmw::action::ActionTraits<FibonacciWireAction>;
using Hook = ibmw::samples::ros2_action_fibonacci::CountdownHook;

std::atomic_bool g_stop{false};

void HandleSignal(int)
{
    g_stop.store(true);
}

std::string ParseActionName(int argc, char** argv)
{
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--action-name") == 0) {
            return argv[i + 1];
        }
    }
    return "/countdown_fibonacci_wire";
}

constexpr uint32_t kMaxDomainId = 232;

// Parses the whole of `text` as a base-10 integer in [min_value, max_value].
bool ParseInteger(const char* text, uint32_t minValue, uint32_t maxValue, uint32_t& out)
{
    if (text == nullptr || *text == '\0') {
        return false;
    }
    const char* end = text + std::strlen(text);
    uint32_t value = 0;
    const auto [ptr, ec] = std::from_chars(text, end, value);
    if (ec != std::errc() || ptr != end || value < minValue || value > maxValue) {
        return false;
    }
    out = value;
    return true;
}

std::optional<uint32_t> ParseDomainId(int argc, char** argv)
{
    const char* flag = "--domain-id";
    const char* text = nullptr;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--domain-id") == 0) {
            text = argv[i + 1];
            break;
        }
    }
    if (text == nullptr) {
        flag = "ROS_DOMAIN_ID";
        text = std::getenv("ROS_DOMAIN_ID");
        if (text == nullptr || std::strlen(text) == 0U) {
            return 0U;
        }
    }
    uint32_t domainId = 0;
    if (!ParseInteger(text, 0, kMaxDomainId, domainId)) {
        std::cerr << "[FAIL] Invalid value for " << flag << ": '" << text << "'" << std::endl;
        return std::nullopt;
    }
    return domainId;
}

} // namespace

int main(int argc, char** argv)
{
    if (std::signal(SIGINT, HandleSignal) == SIG_ERR || std::signal(SIGTERM, HandleSignal) == SIG_ERR) {
        std::cerr << "[FAIL] Cannot install the SIGINT/SIGTERM handlers" << std::endl;
        return 1;
    }

    const auto domainId = ParseDomainId(argc, argv);
    if (!domainId.has_value()) {
        return 2;
    }
    ibmw::action::ActionServerNode<Traits, Hook> server(ParseActionName(argc, argv));
    if (!server.Start(*domainId)) {
        return 1;
    }
    while (!g_stop.load()) {
        std::this_thread::sleep_for(STOP_POLL_INTERVAL);
    }
    return 0;
}
