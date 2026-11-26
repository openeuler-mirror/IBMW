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

#include <csignal>
#include <cstdlib>
#include <iostream>

#include "engine/engine.h"

#include "cpp/core.h"
#include "type_support/ros2/ros2_transport.h"

#include "example_ros2/msg/ros_test_msg.hpp"

using namespace ibmw::runtime::core;

namespace {
constexpr int MS_PER_SECOND = 1000;
// Added to the loop count to fill RosTestMsg::num.
constexpr int MESSAGE_NUM_OFFSET = 1000;
} // namespace

volatile std::sig_atomic_t g_runFlag = 1;

void SignalHandler(int sig)
{
    if (sig == SIGINT || sig == SIGTERM) {
        g_runFlag = 0;
        return;
    }

    // Any other signal: die from it with the default action (raising it with
    // this handler still installed would only re-enter the handler).
    if (std::signal(sig, SIG_DFL) == SIG_ERR || raise(sig) != 0) {
        std::_Exit(EXIT_FAILURE);
    }
};

void PublishUntilStopped(ibmw::Runtime& moduleHandle,
                         ibmw::transport::SenderAccess<example_ros2::msg::RosTestMsg>& publisherAccess,
                         double transportFrq)
{
    uint32_t count = 0;
    while (g_runFlag) {
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<uint32_t>(MS_PER_SECOND / transportFrq)));

        count++;
        MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo, "Loop count : {} -------------------------",
               count);

        // publish ros event
        example_ros2::msg::RosTestMsg msg;
        msg.data = {1, 2, 3, 4};
        msg.num = count + MESSAGE_NUM_OFFSET;

        MW_LOG(moduleHandle.GetLogger(), ibmw::common::util::kLogLevelInfo, "Publish new ros event, data:\n{}",
               example_ros2::msg::to_yaml(msg));
        publisherAccess.Send(msg);
    }
}

int32_t main(int32_t argc, char** argv)
{
    if (signal(SIGINT, SignalHandler) == SIG_ERR || signal(SIGTERM, SignalHandler) == SIG_ERR) {
        std::cerr << "Failed to set up SIGINT/SIGTERM handling." << std::endl;
        return -1;
    }

    std::cout << "Ibmw start." << std::endl;

    try {
        Engine core;

        // Initialize
        Engine::Options options;
        if (argc > 1) {
            options.cfg_file_path = argv[1];
        }

        core.Initialize(options);

        // Create Module
        ibmw::Runtime moduleHandle(core.GetModuleBus().CreateModule("NormalPublisherModule"));

        std::string topicName = "test_topic";
        double transportFrq = 0.5;

        // Read cfg
        auto filePath = moduleHandle.GetConfigurator().GetConfigFilePath();
        if (!filePath.empty()) {
            YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
            topicName = cfgNode["topic"].as<std::string>();
            transportFrq = cfgNode["transport_frq"].as<double>();
        }

        // Register publish type
        auto publisher = moduleHandle.GetTransport().GetPublisher(topicName);
        MW_CHECK_LOG_THROW(moduleHandle.GetLogger(), publisher, ibmw::common::util::kLogLevelError,
                           "Get publisher for topic '{}' failed.", topicName);

        bool ret = ibmw::transport::RegisterSendType<example_ros2::msg::RosTestMsg>(publisher);
        MW_CHECK_LOG_THROW(moduleHandle.GetLogger(), ret, ibmw::common::util::kLogLevelError,
                           "Register publishType failed.");

        ibmw::transport::SenderAccess<example_ros2::msg::RosTestMsg> publisherAccess(publisher);

        // Start
        auto fu = core.AsyncStart();

        // Publish event
        PublishUntilStopped(moduleHandle, publisherAccess, transportFrq);

        // Shutdown
        core.Shutdown();

        // Wait
        fu.wait();
    } catch (const std::exception& e) {
        std::cout << "Ibmw run with exception and exit. " << e.what() << std::endl;
        return -1;
    }

    std::cout << "Ibmw exit." << std::endl;

    return 0;
}
