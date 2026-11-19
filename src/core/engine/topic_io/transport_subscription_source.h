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

#include "base/log_util.h"
#include "engine/topic_io/serialized_message_source.h"
#include "engine/transport/serialized_transport_driver.h"

namespace ibmw::runtime::core::topic_io {

class TransportSubscriptionSource final : public SerializedMessageSource {
public:
    TransportSubscriptionSource(std::string driver_name,
                                ibmw::runtime::core::transport::SerializedTransportOperationsV2 operations,
                                ibmw::runtime::core::transport::SerializedSubscriberOptionsV2 options,
                                const ibmw::common::util::LoggerWrapper& logger);
    ~TransportSubscriptionSource() override;

    void Start(ibmw::transport::SerializedMessageCallback callback) override;
    void Stop() override;
    std::string Description() const override;

private:
    std::string driver_name_;
    ibmw::runtime::core::transport::SerializedTransportOperationsV2 operations_;
    ibmw::runtime::core::transport::SerializedSubscriberOptionsV2 options_;
    const ibmw::common::util::LoggerWrapper& logger_;
    ibmw::runtime::core::transport::SerializedSubscriberHandle handle_;
};

} // namespace ibmw::runtime::core::topic_io
