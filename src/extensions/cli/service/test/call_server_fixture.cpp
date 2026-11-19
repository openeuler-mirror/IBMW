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

#include <chrono>
#include <csignal>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include "cpp/service/rpc_handle.h"
#include "engine/engine.h"
#include "engine/runtime_graph/type_support_registry.h"
#include "nlohmann/json.hpp"
namespace {
volatile std::sig_atomic_t stop = 0;
constexpr int FIXTURE_ARGC = 8;
constexpr auto STOP_POLL_INTERVAL = std::chrono::milliseconds(20);

void Stop(int)
{
    stop = 1;
}

namespace core = ibmw::runtime::core;

struct FixtureTypes {
    ibmw::util::TypeSupportRef request;
    ibmw::util::TypeSupportRef response;
};

struct RequestLog {
    std::ofstream& counter;
    std::mutex& mutex;
};

uint32_t HandleFixtureRequest(const FixtureTypes& types, RequestLog& log, const void* req, void* rsp)
{
    uint32_t code = 0;
    try {
        const auto input = nlohmann::json::parse(types.request.SimpleSerialize("json", req));
        {
            std::lock_guard lock(log.mutex);
            log.counter << input.dump() << std::endl;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(input.value("delay_ms", 0)));
        code = input.value("status", 0u);
        nlohmann::json result;
        if (input.contains("frame_id")) {
            result = {{"code", input.at("sequence_num")}, {"msg", input.at("frame_id")}};
        } else {
            result = {{"sum", input.value("a", int64_t{0}) + input.value("b", int64_t{0})}};
        }
        const auto text = result.dump();
        const ibmw_buffer_view_t buffer{.data = text.data(), .len = text.size()};
        if (!types.response.Deserialize("json", {.data = &buffer, .len = 1}, rsp)) {
            code = IBMW_RPC_STATUS_SVR_HANDLE_FAILED;
        }
    } catch (...) {
        code = IBMW_RPC_STATUS_SVR_HANDLE_FAILED;
    }
    return code;
}

void RegisterFixtureService(core::Engine& engine, char** argv, const std::string& customName, const FixtureTypes& types,
                            ibmw::rpc::ServiceFunc& handler)
{
    engine.RegisterHook(core::After(core::Phase::kInitialize, core::Subsystem::kService), [&engine, argv, &customName,
                                                                                           &types, &handler] {
        const auto* service = engine.GetServiceDispatcher().GetRpcAccess("call-fixture").NativeHandle();
        if (!service->register_service_func(
                service->ctx, ibmw::util::ToIbmwStringView(argv[5]), customName.empty() ? nullptr : customName.c_str(),
                types.request.NativeHandle(), types.response.NativeHandle(), handler.NativeHandle())) {
            throw std::runtime_error("Cannot register fixture service.");
        }
    });
}
} // namespace
int main(int argc, char** argv)
{
    if (argc != FIXTURE_ARGC) {
        return 2;
    }
    try {
        core::runtime_graph::TypeSupportRegistry registry;
        registry.Load(argv[2]);
        const FixtureTypes types{.request = registry.Find(argv[3]), .response = registry.Find(argv[4])};
        if (!types.request || !types.response) {
            throw std::runtime_error("Missing fixture types.");
        }
        std::ofstream counter(argv[6]);
        std::mutex counterMutex;
        RequestLog log{counter, counterMutex};
        std::string customName = argv[7];
        ibmw::rpc::ServiceFunc handler([&types, &log](const ibmw_service_context_base_t*, const void* req, void* rsp,
                                                      ibmw_function_base_t* callback) {
            const uint32_t code = HandleFixtureRequest(types, log, req, rsp);
            const auto* ops = static_cast<const ibmw_function_service_callback_ops_t*>(callback->ops);
            ops->invoker(callback->object_buf, code);
        });
        core::Engine engine;
        RegisterFixtureService(engine, argv, customName, types, handler);
        engine.Initialize({.cfg_file_path = argv[1]});
        if (std::signal(SIGINT, Stop) == SIG_ERR || std::signal(SIGTERM, Stop) == SIG_ERR) {
            throw std::runtime_error("Cannot install the SIGINT/SIGTERM handlers");
        }
        auto running = engine.AsyncStart();
        std::cout << "READY" << std::endl;
        while (!stop) {
            std::this_thread::sleep_for(STOP_POLL_INTERVAL);
        }
        engine.Shutdown();
        running.get();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
