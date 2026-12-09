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
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>

#include "engine/engine.h"
#include "subscriber_module/subscriber_module.h"

namespace {
volatile std::sig_atomic_t g_exitRequested = 0;
void SignalHandler(int)
{
    g_exitRequested = 1;
}

struct Arguments {
    std::string config = "cfg/dma_broker_npu_passthrough_cfg.yaml";
    bool help = false;
};

void Usage()
{
    std::cout << "Usage: dma_broker_npu_passthrough_app [--config FILE] [--help]\n"
                 "Default config: cfg/dma_broker_npu_passthrough_cfg.yaml\n"
                 "Requires a running Broker/Manager and FPGA producer. "
                 "Receives continuously until SIGINT or SIGTERM.\n"
                 "Stop FPGA upload and QDMA before signaling the receiver.\n"
                 "Summary: dma_broker_npu_passthrough_summary.json in the working directory.\n";
}

Arguments Parse(int argc, char** argv)
{
    Arguments args;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--help") {
            args.help = true;
            continue;
        }
        if (key != "--config") {
            throw std::runtime_error("unknown argument: " + key);
        }
        if (i + 1 == argc || std::string(argv[i + 1]).empty() || std::string(argv[i + 1]).starts_with('-')) {
            throw std::runtime_error("--config requires a YAML file path");
        }
        args.config = argv[++i];
    }
    return args;
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const Arguments args = Parse(argc, argv);
        if (args.help) {
            Usage();
            return 0;
        }
        if (std::signal(SIGINT, SignalHandler) == SIG_ERR || std::signal(SIGTERM, SignalHandler) == SIG_ERR) {
            throw std::runtime_error("cannot install exit signal handlers");
        }
        // The Engine must be destroyed before the Module and its callback-owned state.
        dma_broker_npu_passthrough_demo::SubscriberModule module;
        {
            ibmw::runtime::core::Engine engine;
            engine.GetModuleBus().RegisterModule(module.NativeHandle());
            ibmw::runtime::core::Engine::Options options;
            options.cfg_file_path = args.config;
            engine.Initialize(options);
            auto completed = engine.AsyncStart();
            std::cout << "FRAMEWORK_ENGINE_STARTED" << std::endl;
            while (!g_exitRequested &&
                   completed.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
            }
            if (!engine.GetTransportBus().TryPrepareShutdown()) {
                std::ofstream failure(dma_broker_npu_passthrough_demo::SUMMARY_FILE);
                failure << "{\"passed\":false,"
                           "\"errors\":[{\"error\":\"transport shutdown not quiescent; resources retained\"}]}\n";
                failure.close();
                std::cerr << "THREE_ERROR -1 transport shutdown not quiescent; no unsafe teardown" << std::endl;
                std::_Exit(1);
            }
            engine.Shutdown();
            completed.get();
        }
        module.ReleaseResources();
        const bool passed = module.WriteSummary();
        std::cout << (passed ? "FRAMEWORK_DEMO_PASS" : "FRAMEWORK_DEMO_FAIL") << std::endl;
        return passed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "THREE_ERROR -1 " << error.what() << std::endl;
        return 1;
    }
}
