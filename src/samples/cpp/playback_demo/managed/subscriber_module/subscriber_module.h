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

#include "cpp/module_base.h"
#include "generated/playback_demo_subscriber.h"

namespace ibmw::examples::cpp::playback_demo::subscriber_module {

class SubscriberModule final : public ibmw::Module {
public:
    SubscriberModule() = default;
    ~SubscriberModule() override = default;

    ibmw::ModuleDescriptor Info() const override
    {
        return ibmw::ModuleDescriptor{.module_name = "PlaybackSubscriberModule"};
    }

    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

private:
    ibmw::Runtime core_;
    ibmw::transport::ReceiverRef subscriber_;
    generated::PlaybackSubscriber subscriber_adapter_;
    std::string topic_name_ = "playback_demo_topic";
    std::atomic_uint64_t received_count_{0};
};

} // namespace ibmw::examples::cpp::playback_demo::subscriber_module
