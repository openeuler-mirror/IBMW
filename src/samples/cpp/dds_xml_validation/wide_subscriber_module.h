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

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

#include "SerializePoseGraph.ibmw_rpc.srv.h"
#include "cpp/module_base.h"
#include "wide_fixtures.h"

namespace ibmw::samples::dds_xml_wide {

class SubscriberModule final : public ibmw::Module {
public:
    explicit SubscriberModule(std::function<void()> shutdown = {}) : shutdown_(std::move(shutdown)) {}

    ibmw::ModuleDescriptor Info() const override { return {.module_name = "IbmwXmlWideSubscriberModule"}; }

    bool Setup(ibmw::Runtime) override;
    bool Run() override;
    void Stop() override;

    bool Passed() const;
    bool TopicsComplete() const;
    uint32_t ReceivedTopicCount() const;
    void OnServiceRequest(bool valid);

private:
    void RequestShutdown();
    void WaitForResult();

    ibmw::Runtime core_;
    std::function<void()> shutdown_;
    std::atomic<uint16_t> mask_{0};
    std::atomic<bool> service_ok_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> shutdown_requested_{false};
    std::shared_ptr<slam_toolbox::srv::SerializePoseGraphSyncService> service_;
    std::thread timeout_thread_;
};

} // namespace ibmw::samples::dds_xml_wide
