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

#include <cstdlib>
#include <stdexcept>
#include <string_view>

#include "extension_api/ibmw_discovery_provider.h"

namespace {
using namespace ibmw::discovery;

class PluginError final : public std::exception {
public:
    const char* what() const noexcept override { return "plugin-owned diagnostic"; }
};

void FailAt(std::string_view stage)
{
    const char* setting = std::getenv("IBMW_DISCOVERY_TEST_FAILURE");
    const std::string_view failure = setting ? setting : "";
    if (!failure.starts_with(stage)) {
        return;
    }
    if (failure.ends_with("empty")) {
        throw std::runtime_error("");
    }
    // Any value that does not derive from std::exception.
    constexpr int NON_STD_EXCEPTION_VALUE = 42;
    if (failure.ends_with("nonstd")) {
        throw NON_STD_EXCEPTION_VALUE;
    }
    throw PluginError();
}

class Provider final : public DiscoveryProvider {
public:
    void Start(const DiscoveryOptions&) override { FailAt("start"); }
    DiscoverySnapshot Query(std::chrono::steady_clock::time_point) override
    {
        FailAt("query");
        return {};
    }
    void Stop() noexcept override {}
};
} // namespace

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw::discovery::DiscoveryPluginV1 IbmwDiscoveryEntryV1()
{
    FailAt("entry");
    return {.backend = ibmw::discovery::DiscoveryBackend::kDds,
            .create = []() -> ibmw::discovery::DiscoveryProvider* {
                FailAt("create");
                return new Provider;
            },
            .destroy = [](ibmw::discovery::DiscoveryProvider* provider) noexcept { delete provider; }};
}
