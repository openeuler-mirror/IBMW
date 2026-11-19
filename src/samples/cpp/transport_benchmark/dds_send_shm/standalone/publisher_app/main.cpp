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

// dds_send_publisher_app: standalone publisher process for the
// standard non-loaned DDS Send benchmark. Pair with
// dds_send_subscriber_app (see start_dds_send.sh). No iox-roudi
// needed -- FastDDS owns its own SHM segment via DataSharing /
// SharedMemoryTransport.
//
// Unlike dds_loaned, the publish path goes through `ibmw::transport::Send()`,
// which the engine routes to the dds driver via the yaml
// `messaging.publishers` rule. The dds driver CDR-serializes via
// GenericDdsPubSubType<T>::serialize, then FastDDS hands the bytes to
// its transport (SHM if both peers advertise it, UDP otherwise). The dds
// driver is still injected so the module can wait for the writer to match
// a subscriber before its first publish.

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

#include "cpp/core.h"
#include "engine/engine.h"

// IBMW_R1_EXEMPT_BEGIN
#include "dds_ext/dds_transport_driver.h"
// IBMW_R1_EXEMPT_END
#include "publisher_module/publisher_module.h"

using namespace ibmw::runtime::core;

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

int main(int argc, char** argv)
{
    if (!InstallSignalHandlers()) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return -1;
    }

    if (argc <= 1) {
        std::cerr << "Usage: " << argv[0] << " <publisher.yaml>\n";
        return -1;
    }

    try {
        Engine engine;
        ScopedSignalCore signalCore(&engine);

        ibmw::samples::transport_benchmark::dds_send_shm::PublisherModule pub;
        engine.GetModuleBus().RegisterModule(pub.NativeHandle());

        Engine::Options options;
        options.cfg_file_path = argv[1];
        engine.Initialize(options);

        // IBMW_R2_EXEMPT_BEGIN: driver injected only for the bounded match wait
        // IBMW_R3_EXEMPT_BEGIN
        for (auto* td : engine.GetTransportBus().GetUsedTransportDriver()) {
            if (td->Name() == "dds") {
                pub.SetDdsDriver(dynamic_cast<ibmw::extensions::dds_extension::DdsTransportDriver*>(td));
                break;
            }
        }
        // IBMW_R3_EXEMPT_END
        // IBMW_R2_EXEMPT_END

        engine.Start();
        engine.Shutdown();
    } catch (const std::exception& e) {
        std::cerr << "dds_send_shm publisher exception: " << e.what() << "\n";
        return -1;
    }
    return 0;
}
