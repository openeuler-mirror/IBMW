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

// iox_loaned_ctx_publisher_app: standalone publisher process for the
// zero-copy ctx-meta benchmark. Pair with iox_loaned_ctx_subscriber_app
// and a running iox-roudi daemon (see start_iox_loaned_ctx.sh).
// The iceoryx driver is looked up through GetTransportBus() and injected
// into the module after engine.Initialize() returns -- mirrors the
// iox_loaned_pod and DDS loaned_message_demo patterns.

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#include "cpp/core.h"
#include "engine/engine.h"

// IBMW_R1_EXEMPT_BEGIN
#include "iceoryx_ext/iceoryx_transport_driver.h"
// IBMW_R1_EXEMPT_END
#include "publisher_module/publisher_module.h"

using namespace ibmw::runtime::core;
namespace iox_ext = ibmw::extensions::iceoryx_extension;

namespace {
// Program name plus the --signal-regression[-stuck] option.
constexpr int SIGNAL_REGRESSION_ARGC = 2;
} // namespace

// SIGINT/SIGTERM only write the signal number to a pipe (async-signal-safe);
// main blocks in read() on the other end instead of polling a flag.
int g_signal_pipe[2] = {-1, -1};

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
    return std::signal(SIGINT, SignalHandler) != SIG_ERR && std::signal(SIGTERM, SignalHandler) != SIG_ERR;
}

// Blocks until SIGINT or SIGTERM has been received.
void WaitForShutdownSignal()
{
    unsigned char sig = 0;
    while (true) {
        const ssize_t n = read(g_signal_pipe[0], &sig, 1);
        if (n == 1) {
            return;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        std::cerr << "signal pipe read failed: " << std::strerror(errno) << "\n";
        return;
    }
}

// Returns the engine's iceoryx transport driver, or nullptr when it is not in use.
iox_ext::IceoryxTransportDriver* FindIceoryxDriver(Engine& engine)
{
    for (auto* td : engine.GetTransportBus().GetUsedTransportDriver()) {
        if (td->Name() == "iceoryx") {
#if defined(__OHOS__) || defined(__OHOS)
            // OHOS hides RTTI identity across this plugin boundary.
            return static_cast<iox_ext::IceoryxTransportDriver*>(td);
#else
            return dynamic_cast<iox_ext::IceoryxTransportDriver*>(td);
#endif
        }
    }
    return nullptr;
}

int main(int argc, char** argv)
{
    if (!InstallSignalHandlers()) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return -1;
    }

    if (argc == SIGNAL_REGRESSION_ARGC &&
        (std::strcmp(argv[1], "--signal-regression") == 0 || std::strcmp(argv[1], "--signal-regression-stuck") == 0)) {
        std::cout << "SIGNAL_REGRESSION_ACTIVE" << std::endl;
        WaitForShutdownSignal();
        if (std::strcmp(argv[1], "--signal-regression-stuck") == 0) {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }
        std::cout << "SIGNAL_REGRESSION_OWNER_MAIN" << std::endl;
        return 0;
    }

    if (argc <= 1) {
        std::cerr << "Usage: " << argv[0] << " <publisher.yaml>\n";
        return -1;
    }

    try {
        Engine engine;
        ibmw::samples::transport_benchmark::iox_loaned_ctx::PublisherModule pub;
        engine.GetModuleBus().RegisterModule(pub.NativeHandle());

        Engine::Options options;
        options.cfg_file_path = argv[1];
        engine.Initialize(options);

        iox_ext::IceoryxTransportDriver* driver = FindIceoryxDriver(engine);
        if (driver == nullptr) {
            std::cerr << "iceoryx driver not found in TransportBus\n";
            return -1;
        }
        pub.SetIceoryxDriver(driver);

        std::cout << "PERF_PUBLISHER_READY" << std::endl;
        auto stopped = engine.AsyncStart();
        WaitForShutdownSignal();
        engine.Shutdown();
        stopped.get();
    } catch (const std::exception& e) {
        std::cerr << "iox_loaned_ctx publisher exception: " << e.what() << "\n";
        return -1;
    }
    return 0;
}
