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

#include "cpp/core.h"
#include "engine/engine.h"
#include "../../managed/point_publisher_module/point_publisher_module.h"
#include "../../managed/point_subscriber_module/point_subscriber_module.h"

using namespace ibmw::runtime::core;
using namespace ibmw::examples::ros2_point_demo;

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

    std::cout << "========================================\n";
    std::cout << "ROS2 Point Demo (Plain Type Zero-Copy)\n";
    std::cout << "========================================\n";

    try {
        Engine core;
        ScopedSignalCore signalCore(&core);

        // Register modules
        PointPublisherModule publisherModule;
        PointSubscriberModule subscriberModule;

        core.GetModuleBus().RegisterModule(publisherModule.NativeHandle());
        core.GetModuleBus().RegisterModule(subscriberModule.NativeHandle());

        // Initialize
        Engine::Options options;
        if (argc > 1) {
            options.cfg_file_path = argv[1];
        } else {
            std::cerr << "Usage: " << argv[0] << " <config_file_path>\n";
            std::cerr << "Example: " << argv[0] << " ./cfg/ros2_point_cfg.yaml\n";
            return -1;
        }

        core.Initialize(options);

        // Start
        std::cout << "Starting ROS2 Point Demo...\n";
        std::cout << "Publisher: Publishing geometry_msgs::msg::Point (Plain type)\n";
        std::cout << "Subscriber: Listening for Point messages\n";
        std::cout << "\nPress Ctrl+C to exit\n";
        std::cout << "========================================\n";

        core.Start();

        // Shutdown
        core.Shutdown();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return -1;
    }

    std::cout << "\nROS2 Point Demo exit.\n";
    return 0;
}
