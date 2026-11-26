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

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

#include "engine/engine.h"

#include "cpp/core.h"

#include "RosTestRpc.ibmw_rpc.srv.h"

using namespace ibmw::runtime::core;

namespace {
// Code returned in every RosTestRpc response of the demo.
constexpr int64_t SAMPLE_RESPONSE_CODE = 123;
} // namespace

class RosTestRpcSyncServiceImpl : public example_ros2::srv::RosTestRpcSyncService {
public:
    explicit RosTestRpcSyncServiceImpl(ibmw::Runtime moduleHandle) : module_handle_(moduleHandle) {}
    ~RosTestRpcSyncServiceImpl() override = default;

    ibmw::rpc::Status RosTestRpc(ibmw::rpc::ContextRef ctx, const example_ros2::srv::RosTestRpc_Request& req,
                                 example_ros2::srv::RosTestRpc_Response& rsp) override
    {
        rsp.code = SAMPLE_RESPONSE_CODE;

        MW_LOG(module_handle_.GetLogger(), ibmw::common::util::kLogLevelInfo,
               "Get new service call. context: {}, req:\n{}", ctx.ToString(), example_ros2::srv::to_yaml(req));

        return ibmw::rpc::Status();
    }

private:
    ibmw::Runtime module_handle_;
};

// SIGINT/SIGTERM only write the signal number to a pipe (async-signal-safe);
// a watcher thread calls Engine::Shutdown(), which logs and locks.
std::mutex g_core_mutex;
Engine* global_core_ptr = nullptr;
int g_signal_pipe[2] = {-1, -1};

// Makes `core` the target of SIGINT/SIGTERM while in scope.
class ScopedSignalCore {
public:
    explicit ScopedSignalCore(Engine* core) { Set(core); }
    ~ScopedSignalCore() { Set(nullptr); }
    ScopedSignalCore(const ScopedSignalCore&) = delete;
    ScopedSignalCore& operator=(const ScopedSignalCore&) = delete;

private:
    static void Set(Engine* core)
    {
        std::lock_guard<std::mutex> lck(g_core_mutex);
        global_core_ptr = core;
    }
};

void SignalHandler(int sig)
{
    const int savedErrno = errno;
    const unsigned char byte = static_cast<unsigned char>(sig);
    [[maybe_unused]] auto ret = write(g_signal_pipe[1], &byte, 1);
    errno = savedErrno;
}

bool InstallSignalHandlers()
{
    if (pipe2(g_signal_pipe, O_CLOEXEC) != 0 || fcntl(g_signal_pipe[1], F_SETFL, O_NONBLOCK) != 0) {
        return false;
    }
    std::thread([] {
        unsigned char sig = 0;
        while (true) {
            const ssize_t n = read(g_signal_pipe[0], &sig, 1);
            if (n != 1) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                return;
            }
            std::lock_guard<std::mutex> lck(g_core_mutex);
            if (global_core_ptr == nullptr) {
                // No engine (anymore): die from the signal, or exit if it cannot be re-raised.
                if (std::signal(sig, SIG_DFL) == SIG_ERR || raise(sig) != 0) {
                    std::_Exit(EXIT_FAILURE);
                }
                continue;
            }
            global_core_ptr->Shutdown();
        }
    }).detach();
    return std::signal(SIGINT, SignalHandler) != SIG_ERR && std::signal(SIGTERM, SignalHandler) != SIG_ERR;
}

int32_t main(int32_t argc, char** argv)
{
    if (!InstallSignalHandlers()) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return -1;
    }

    std::cout << "Ibmw start." << std::endl;

    try {
        Engine core;
        ScopedSignalCore signalCore(&core);

        // Initialize
        Engine::Options options;
        if (argc > 1) {
            options.cfg_file_path = argv[1];
        }

        core.Initialize(options);

        // Create Module
        ibmw::Runtime moduleHandle(core.GetModuleBus().CreateModule("NormalRpcSyncServerModule"));

        // Create service
        auto servicePtr = std::make_shared<RosTestRpcSyncServiceImpl>(moduleHandle);

        // Register service
        bool ret = moduleHandle.GetService().RegisterService(servicePtr.get());
        MW_CHECK_LOG_THROW(moduleHandle.GetLogger(), ret, ibmw::common::util::kLogLevelError,
                           "Register service failed.");

        MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo, "Register service succeeded.");

        // Start
        core.Start();

        // Shutdown
        core.Shutdown();
    } catch (const std::exception& e) {
        std::cout << "Ibmw run with exception and exit. " << e.what() << std::endl;
        return -1;
    }

    std::cout << "Ibmw exit." << std::endl;

    return 0;
}
