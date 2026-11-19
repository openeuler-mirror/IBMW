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

#include <memory>

#include "engine/topic_io/serialized_message_source.h"
#include "engine/runtime_graph/topic_advertisement.h"

namespace ibmw::runtime::core::topic_io {

using ibmw::runtime::core::runtime_graph::TopicAdvertisement;

class RuntimeTapClient {
public:
    RuntimeTapClient() = default;
    virtual ~RuntimeTapClient() = default;

    virtual void StartTap(const TopicAdvertisement& advertisement,
                          ibmw::transport::SerializedMessageCallback callback) = 0;
    virtual void StopTap() = 0;
};

class RuntimeTapSource final : public SerializedMessageSource {
public:
    RuntimeTapSource(TopicAdvertisement advertisement, std::unique_ptr<RuntimeTapClient> client);
    ~RuntimeTapSource() override;

    void Start(ibmw::transport::SerializedMessageCallback callback) override;
    void Stop() override;
    std::string Description() const override;

private:
    TopicAdvertisement advertisement_;
    std::unique_ptr<RuntimeTapClient> client_;
    bool started_ = false;
};

} // namespace ibmw::runtime::core::topic_io
