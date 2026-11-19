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
#include <string>
#include <thread>
#include <vector>

#include "cpp/module_base.h"

namespace ibmw::examples::cpp::record_smoke_test {

class RecordSmokeModule final : public ibmw::Module {
public:
    RecordSmokeModule(std::string moduleName, std::string messageKind);
    ~RecordSmokeModule() override = default;

    ibmw::ModuleDescriptor Info() const override { return ibmw::ModuleDescriptor{.module_name = module_name_}; }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    void LoadConfig();
    void RegisterEndpoints();
    bool RegisterPublisher(ibmw::transport::SenderRef publisher);
    bool RegisterSubscriber(ibmw::transport::ReceiverRef subscriber, const std::string& topic);
    void PublishLoop();
    void Publish(ibmw::transport::SenderRef publisher, uint64_t sequence);
    void PublishClock(uint64_t timestampNs);

    const std::string module_name_;
    const std::string message_kind_;
    ibmw::Runtime core_;
    std::vector<std::string> publish_topics_;
    std::vector<std::string> subscribe_topics_;
    std::vector<ibmw::transport::SenderRef> publishers_;
    std::vector<ibmw::transport::ReceiverRef> subscribers_;
    ibmw::transport::SenderRef clock_publisher_;
    std::string clock_topic_;
    double frequency_hz_ = 10.0;
    uint64_t clock_start_ns_ = 100123456789ull;
    uint64_t clock_step_ns_ = 40000000ull;
    uint32_t clock_delay_ms_ = 0;
    std::atomic_bool running_{false};
    std::atomic_uint64_t received_count_{0};
    std::thread worker_;
};

} // namespace ibmw::examples::cpp::record_smoke_test
