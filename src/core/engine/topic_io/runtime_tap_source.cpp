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

#include "engine/topic_io/runtime_tap_source.h"

#include "base/exception.h"

namespace ibmw::runtime::core::topic_io {

RuntimeTapSource::RuntimeTapSource(TopicAdvertisement advertisement, std::unique_ptr<RuntimeTapClient> client)
    : advertisement_(std::move(advertisement)), client_(std::move(client))
{
    MW_ASSERT(client_ != nullptr, "RuntimeTapClient cannot be null.");
}

RuntimeTapSource::~RuntimeTapSource()
{
    try {
        Stop();
    } catch (...) {
        // A destructor must not throw; stopping is best effort.
    }
}

void RuntimeTapSource::Start(ibmw::transport::SerializedMessageCallback callback)
{
    MW_ASSERT(!started_, "Runtime tap is already started.");
    client_->StartTap(advertisement_, std::move(callback));
    started_ = true;
}

void RuntimeTapSource::Stop()
{
    if (!started_) {
        return;
    }
    client_->StopTap();
    started_ = false;
}

std::string RuntimeTapSource::Description() const
{
    return "runtime tap (runtime " + advertisement_.runtime_id + ")";
}

} // namespace ibmw::runtime::core::topic_io
