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
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "cpp/module_base.h"
#include "generated/play_smoke_subscriber.h"

namespace ibmw::examples::cpp::play_smoke_test {

class PlaySmokeSubscriberModule final : public ibmw::Module {
public:
    PlaySmokeSubscriberModule(std::string name, std::string serialization);
    ~PlaySmokeSubscriberModule() override = default;

    ibmw::ModuleDescriptor Info() const override { return ibmw::ModuleDescriptor{.module_name = name_}; }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    bool Subscribe(ibmw::transport::ReceiverRef subscriber, const std::string& topic);
    void Receive(const std::string& topic, generated::ReceivedMessage message);

    const std::string name_;
    const std::string serialization_;
    ibmw::Runtime core_;
    std::vector<std::string> topics_;
    std::vector<ibmw::transport::ReceiverRef> subscribers_;
    std::filesystem::path output_path_;
    std::ofstream output_;
    std::mutex output_mutex_;
    std::atomic_uint64_t received_{0};
};

} // namespace ibmw::examples::cpp::play_smoke_test
