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

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/runtime_graph/topic_advertisement.h"
#include "engine/topic_io/serialized_message_source.h"
#include "engine/transport/serialized_subscriber.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core::topic_io {

struct RegistrySubscription {
    runtime_graph::TopicAdvertisement publisher;
    std::string driver;
};

using RegistrySubscriptionFilter = std::function<bool(const RegistrySubscription&)>;

// Registry discovery does not prescribe a capture transport. Pick one direct
// route covering all publishers, or one advertised Tap for each publisher.
std::vector<RegistrySubscription> SelectRegistrySubscriptions(
    const std::vector<runtime_graph::TopicAdvertisement>& advertisements,
    const RegistrySubscriptionFilter& available = {});
std::string RegistrySubscriptionKey(const RegistrySubscription& subscription);
std::string RegistrySubscriptionConnectionKey(const RegistrySubscription& subscription);
YAML::Node RegistrySubscriptionConfig(const RegistrySubscription& subscription);
transport::SerializedSubscriberOptionsV2 RegistrySubscriberOptions(const RegistrySubscription& subscription);

// Shared by record and active topic commands. Sources must be stopped and
// destroyed before this owner. Typed subscriptions attach before StartPending;
// after startup only previously registered typed subscriptions can be reused.
class RegistrySubscriptionRuntime final {
public:
    RegistrySubscriptionRuntime();
    ~RegistrySubscriptionRuntime();
    bool Available(const RegistrySubscription& subscription) const;
    std::unique_ptr<SerializedMessageSource> Create(const RegistrySubscription& subscription);
    void StartPending();
    void Stop();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ibmw::runtime::core::topic_io
