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
#include <mutex>
#include <string>
#include <vector>

#include "cpp/executor/executor.h"
#include "engine/isubsystem.h"
#include "engine/transport/serialized_transport_driver.h"
#include "engine/transport/transport_driver.h"
#include "engine/transport/transport_driver_capabilities.h"
#include "engine/transport/transport_access.h"
#include "engine/core_types.h"

namespace ibmw::runtime::core::transport {

class TransportBus : public ISubsystem {
public:
    struct Options {
        struct DriverOptions {
            std::string type;
            YAML::Node options;
        };
        std::vector<DriverOptions> drivers_options;

        struct PubTopicOptions {
            std::string topic_name;
            std::vector<std::string> enable_drivers;
            std::vector<std::string> enable_filters;
        };
        std::vector<PubTopicOptions> pub_topics_options;

        struct SubTopicOptions {
            std::string topic_name;
            std::vector<std::string> enable_drivers;
            std::vector<std::string> enable_filters;
        };
        std::vector<SubTopicOptions> sub_topics_options;
    };

public:
    TransportBus() = default;
    ~TransportBus() override = default;

    TransportBus(const TransportBus&) = delete;
    TransportBus& operator=(const TransportBus&) = delete;

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;
    bool CanShutdownFromCurrentThread() const noexcept;
    bool TryPrepareShutdown();
    bool TryShutdown();

    const Options& GetOptions() const { return options_; }

    std::list<std::pair<std::string, std::string>> GenInitializationReport() const override;

    void RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr);
    void RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr,
                                 TransportDriverCapabilitiesV1 capabilities);
    void RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr,
                                 TransportDriverCapabilitiesV1 capabilities,
                                 const SerializedTransportCapabilityV2& serializedCapability);

    void RegisterGetExecutorFunc(
        const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

    const TransportAccess& GetBusAccess(const util::ModuleDetailInfo& moduleInfo);
    const TransportAccess& GetBusAccess(std::string_view moduleName = "core")
    {
        return GetBusAccess(util::ModuleDetailInfo{.module_name = std::string(moduleName), .pkg_path = "core"});
    }

    void RegisterPublishFilter(std::string_view name, FrameworkAsyncTransportFilter&& filter);
    void RegisterSubscribeFilter(std::string_view name, FrameworkAsyncTransportFilter&& filter);

    void AddPassedContextMetaKeys(const std::unordered_set<std::string>& keys);

    bool OnMessage(MessageHandlerWrapper&& wrapper)
    {
        return transport_driver_dispatcher_.OnMessage(std::move(wrapper));
    }
    bool RegisterSendType(SendTypeWrapper&& wrapper)
    {
        return transport_driver_dispatcher_.RegisterSendType(std::move(wrapper));
    }
    bool RegisterSendType(SendTypeWrapper&& wrapper, const std::vector<TransportDriver*>& drivers)
    {
        return transport_driver_dispatcher_.RegisterSendType(std::move(wrapper), drivers);
    }
    void Send(MessageFrame&& wrapper) { transport_driver_dispatcher_.Send(std::move(wrapper)); }

    uint64_t RegisterPublishTap(TransportDriverDispatcher::PublishTap tap)
    {
        return transport_driver_dispatcher_.RegisterPublishTap(std::move(tap));
    }
    bool UnregisterPublishTap(uint64_t handle) { return transport_driver_dispatcher_.UnregisterPublishTap(handle); }

    const TransportCatalog* GetTransportCatalog() const;
    const std::vector<TransportDriver*>& GetUsedTransportDriver() const;
    const SerializedTransportCapabilityV2* GetSerializedTransportCapability(
        const TransportDriver& driver) const noexcept;
    const TransportDriverDispatcher& GetTransportDriverDispatcher() const;

    const FrameworkAsyncTransportFilterBus& GetPublishFilterBus() const;
    const FrameworkAsyncTransportFilterBus& GetSubscribeFilterBus() const;

private:
    void RegisterInProcessTransport();
    void RegisterDebugLogFilter();
    bool CanShutdownFromCurrentThreadUnlocked() const noexcept;
    bool TryPrepareShutdownUnlocked();
    std::vector<std::string> InitializeDrivers();
    template <class TopicIndexMap, class TopicDriverInfo>
    void AppendTopicRows(std::vector<std::vector<std::string>>& topicInfoTable, const TopicIndexMap& topicIndexMap,
                         const TopicDriverInfo& topicDriverInfo,
                         const FrameworkAsyncTransportFilterBus& filterBus) const;

private:
    Options options_;

    std::function<ibmw::executor::ExecutorHandle(std::string_view)> get_executor_func_;

    std::unordered_set<std::string> passed_context_meta_keys_;

    FrameworkAsyncTransportFilterBus publish_filter_bus_;
    FrameworkAsyncTransportFilterBus subscribe_filter_bus_;

    std::unique_ptr<TransportCatalog> transport_catalog_ptr_;

    std::vector<std::unique_ptr<TransportDriver>> transport_driver_vec_;
    std::vector<TransportDriver*> used_transport_driver_vec_;
    std::unordered_map<const TransportDriver*, TransportDriverCapabilitiesV1> transport_driver_capabilities_map_;
    std::unordered_map<const TransportDriver*, SerializedTransportCapabilityV2> serialized_transport_capabilities_map_;

    TransportDriverDispatcher transport_driver_dispatcher_;

    class TransportAccessWrap {
    public:
        TransportAccessWrap(std::string_view inputPkgPath, std::string_view inputModuleName,
                            ibmw::common::util::LoggerWrapper& logger, TransportDriverDispatcher& transportDriverBus,
                            const std::unordered_set<std::string>& passedContextMetaKeys,
                            std::atomic_bool& transportAccessStartFlag)
            : pkg_path(inputPkgPath),
              module_name(inputModuleName),
              transport_handle_access(pkg_path, module_name, logger, transportDriverBus, passedContextMetaKeys,
                                      transportAccessStartFlag, publisher_access_map, subscriber_access_map)
        {}

        const std::string pkg_path;
        const std::string module_name;

        TransportAccess::SenderAccessMap publisher_access_map;
        TransportAccess::ReceiverAccessMap subscriber_access_map;
        TransportAccess transport_handle_access;
    };

    std::atomic_bool transport_access_start_flag_ = false;
    mutable std::mutex shutdown_mutex_;
    bool shutdown_prepared_ = false;
    std::unordered_set<const TransportDriver*> prepared_shutdown_drivers_;
    std::unordered_map<std::string, std::unique_ptr<TransportAccessWrap>> transport_access_wrap_map_;
};

} // namespace ibmw::runtime::core::transport
