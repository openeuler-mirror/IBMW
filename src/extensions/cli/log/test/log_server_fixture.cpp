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

// Independent runtime using the real log extension and module-facing logger API.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <csignal>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include "engine/engine.h"

namespace {
volatile std::sig_atomic_t stopped = 0;
constexpr auto POLL_INTERVAL = std::chrono::milliseconds(10);
constexpr size_t LONG_LOGGER_NAME_LENGTH = 2048;

void Stop(int)
{
    stopped = 1;
}

namespace core = ibmw::runtime::core;

struct FixtureLoggers {
    ibmw::logger::LoggerRef car;
    ibmw::logger::LoggerRef other;
};

void RegisterLoggers(core::Engine& engine, FixtureLoggers& loggers)
{
    engine.RegisterHook(core::After(core::Phase::kInitialize, core::Subsystem::kLogger), [&engine, &loggers] {
        auto& logging = engine.GetLoggingSubsystem();
        loggers.car = ibmw::logger::LoggerRef(
            logging
                .GetLoggerAccess(core::util::ModuleDetailInfo{.module_name = "CarModule", .use_default_log_lvl = true})
                .NativeHandle());
        loggers.other = ibmw::logger::LoggerRef(logging
                                                    .GetLoggerAccess(core::util::ModuleDetailInfo{
                                                        .module_name = "OtherModule", .use_default_log_lvl = true})
                                                    .NativeHandle());
        logging.GetLoggerAccess("中文模块");
        logging.GetLoggerAccess(std::string(LONG_LOGGER_NAME_LENGTH, 'x'));
    });
}

// Console uses one sequential executor. The final marker is submitted
// after the tested messages, allowing the test to await a complete batch.
void LogBatch(const FixtureLoggers& loggers, const std::string& token)
{
    for (unsigned level = 0; level < IBMW_LOG_LEVEL_OFF; ++level) {
        const auto message = token + ":" + std::to_string(level);
        loggers.car.Log(level, __LINE__, __FILE__, __func__, message.data(), message.size());
    }
    const auto end = token + ":END";
    loggers.other.Log(IBMW_LOG_LEVEL_FATAL, __LINE__, __FILE__, __func__, end.data(), end.size());
}

void LogUntilStopped(const FixtureLoggers& loggers, const char* tokenPath)
{
    std::string previous;
    while (!stopped) {
        std::string token;
        std::getline(std::ifstream(tokenPath), token);
        if (!token.empty() && token != previous) {
            LogBatch(loggers, token);
            previous = token;
        }
        std::this_thread::sleep_for(POLL_INTERVAL);
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        return 2;
    }
    try {
        core::Engine engine;
        FixtureLoggers loggers;
        std::atomic_bool ready = false;
        RegisterLoggers(engine, loggers);
        engine.RegisterHook(core::AfterPhase(core::Phase::kStart), [&ready] { ready = true; });
        engine.Initialize({.cfg_file_path = argv[1]});
        if (std::signal(SIGINT, Stop) == SIG_ERR || std::signal(SIGTERM, Stop) == SIG_ERR) {
            throw std::runtime_error("Cannot install the SIGINT/SIGTERM handlers");
        }
        auto running = engine.AsyncStart();
        while (!ready && running.wait_for(POLL_INTERVAL) != std::future_status::ready) {
        }
        if (!ready) {
            running.get();
            throw std::runtime_error("Runtime did not start.");
        }
        std::cout << "READY" << std::endl;
        LogUntilStopped(loggers, argv[2]);
        engine.Shutdown();
        running.get();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
