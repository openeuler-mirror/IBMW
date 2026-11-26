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
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "base/log_util.h"
#include "cpp/util/type_support.h"
#include "engine/transport/transport_driver.h"
#include "engine/topic_io/serialized_message_source.h"
#include "engine/runtime_graph/topic_advertisement.h"

namespace ibmw::runtime::core::topic_io {

using ibmw::runtime::core::runtime_graph::TopicAdvertisement;

class CachedTransportSubscriptionRegistry {
public:
    explicit CachedTransportSubscriptionRegistry(const ibmw::common::util::LoggerWrapper& logger) : logger_(logger) {}

    struct SubscriptionState {
        std::mutex mutex;
        std::condition_variable idle_cv;
        bool active = false;
        size_t in_flight = 0;
        ibmw::transport::SerializedMessageCallback callback;
        TopicAdvertisement advertisement;
        std::string driver_name;
        std::exception_ptr error;
        std::atomic<uint64_t> loaned_sequence{0};
        const ibmw::common::util::LoggerWrapper* logger = nullptr;
        // Set after the first dropped undersized loan has been reported.
        std::atomic<bool> undersized_loan_reported{false};
        // The in_flight deliveries, linked through their stack frames: Stop()
        // from a subscription callback must not wait for the delivery it runs in.
        struct Delivery {
            std::thread::id thread;
            Delivery* prev = nullptr;
            Delivery* next = nullptr;
        };
        Delivery* deliveries = nullptr;
    };

    std::shared_ptr<SubscriptionState> Attach(std::string driverName, std::string moduleName,
                                              ibmw::runtime::core::transport::TransportDriver& driver,
                                              const TopicAdvertisement& advertisement,
                                              ibmw::util::TypeSupportRef typeSupport,
                                              const ibmw::transport::QosDescriptor& requestedQos,
                                              ibmw::transport::SerializedMessageCallback callback);

private:
    std::shared_ptr<SubscriptionState> ReactivateExisting(const std::string& subscriptionKey, std::string& driverName,
                                                          const TopicAdvertisement& advertisement,
                                                          ibmw::transport::SerializedMessageCallback& callback);

    const ibmw::common::util::LoggerWrapper& logger_;
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<SubscriptionState>> states_;
    std::vector<std::unique_ptr<ibmw::runtime::core::transport::MessageHandlerWrapper>> handlers_;
    std::vector<std::unique_ptr<ibmw::runtime::core::transport::LoanedMessageHandlerWrapper>> loaned_handlers_;
};

class CachedTransportSubscriptionSource final : public SerializedMessageSource {
public:
    CachedTransportSubscriptionSource(std::string driverName, std::string moduleName,
                                      ibmw::runtime::core::transport::TransportDriver& driver,
                                      TopicAdvertisement advertisement, ibmw::util::TypeSupportRef typeSupport,
                                      CachedTransportSubscriptionRegistry& registry,
                                      ibmw::transport::QosDescriptor requestedQos = {});
    ~CachedTransportSubscriptionSource() override;

    void Start(ibmw::transport::SerializedMessageCallback callback) override;
    void Stop() override;
    std::string Description() const override;

private:
    std::string driver_name_;
    std::string module_name_;
    ibmw::runtime::core::transport::TransportDriver& driver_;
    TopicAdvertisement advertisement_;
    ibmw::util::TypeSupportRef type_support_;
    CachedTransportSubscriptionRegistry& registry_;
    ibmw::transport::QosDescriptor requested_qos_;
    std::shared_ptr<CachedTransportSubscriptionRegistry::SubscriptionState> state_;
};

} // namespace ibmw::runtime::core::topic_io
