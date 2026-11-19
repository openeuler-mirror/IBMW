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

#include "engine/transport/transport_bus.h"
#include "engine/transport/transport_driver_tools.h"
#include "engine/transport/inprocess_transport.h"
#include "engine/transport/internal/debug_log_format.h"
#include "engine/core_types.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace YAML {
template <>
struct convert<ibmw::runtime::core::transport::TransportBus::Options> {
    using Options = ibmw::runtime::core::transport::TransportBus::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["drivers"] = YAML::Node();
        for (const auto& driver : rhs.drivers_options) {
            Node driverOptionsNode;
            driverOptionsNode["type"] = driver.type;
            driverOptionsNode["options"] = driver.options;
            node["drivers"].push_back(driverOptionsNode);
        }

        node["publishers"] = YAML::Node();
        for (const auto& pubTopicOptions : rhs.pub_topics_options) {
            Node pubTopicOptionsNode;
            pubTopicOptionsNode["topic"] = pubTopicOptions.topic_name;
            pubTopicOptionsNode["enable_drivers"] = pubTopicOptions.enable_drivers;
            pubTopicOptionsNode["enable_filters"] = pubTopicOptions.enable_filters;
            node["publishers"].push_back(pubTopicOptionsNode);
        }

        node["subscribers"] = YAML::Node();
        for (const auto& subTopicOptions : rhs.sub_topics_options) {
            Node subTopicOptionsNode;
            subTopicOptionsNode["topic"] = subTopicOptions.topic_name;
            subTopicOptionsNode["enable_drivers"] = subTopicOptions.enable_drivers;
            subTopicOptionsNode["enable_filters"] = subTopicOptions.enable_filters;
            node["subscribers"].push_back(subTopicOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["drivers"] && node["drivers"].IsSequence()) {
            for (const auto& driverOptionsNode : node["drivers"]) {
                auto driverOptions = Options::DriverOptions{.type = driverOptionsNode["type"].as<std::string>()};

                if (driverOptionsNode["options"]) {
                    driverOptions.options = driverOptionsNode["options"];
                } else {
                    driverOptions.options = YAML::Node(YAML::NodeType::Null);
                }

                rhs.drivers_options.emplace_back(std::move(driverOptions));
            }
        }

        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pubTopicOptionsNode : node["publishers"]) {
                auto pubTopicOptions = Options::PubTopicOptions{
                    .topic_name = pubTopicOptionsNode["topic"].as<std::string>(),
                    .enable_drivers = pubTopicOptionsNode["enable_drivers"].as<std::vector<std::string>>()};

                if (pubTopicOptionsNode["enable_filters"]) {
                    pubTopicOptions.enable_filters =
                        pubTopicOptionsNode["enable_filters"].as<std::vector<std::string>>();
                }

                rhs.pub_topics_options.emplace_back(std::move(pubTopicOptions));
            }
        }

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& subTopicOptionsNode : node["subscribers"]) {
                auto subTopicOptions = Options::SubTopicOptions{
                    .topic_name = subTopicOptionsNode["topic"].as<std::string>(),
                    .enable_drivers = subTopicOptionsNode["enable_drivers"].as<std::vector<std::string>>()};

                if (subTopicOptionsNode["enable_filters"]) {
                    subTopicOptions.enable_filters =
                        subTopicOptionsNode["enable_filters"].as<std::vector<std::string>>();
                }

                rhs.sub_topics_options.emplace_back(std::move(subTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::transport {

namespace {

// Column of the topic info tables that lists the modules of a topic.
constexpr size_t TOPIC_TABLE_MODULE_COLUMN = 2;

bool IsTransportShutdownProfileEnabled()
{
    const char* value = std::getenv("IBMW_TRANSPORT_SHUTDOWN_PROFILE");
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

} // namespace

void TransportBus::Initialize(YAML::Node optionsNode)
{
    RegisterInProcessTransport();
    RegisterDebugLogFilter();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Transport bus can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    transport_catalog_ptr_ = std::make_unique<TransportCatalog>();
    transport_catalog_ptr_->SetLogger(logger_ptr_);

    transport_driver_dispatcher_.SetLogger(logger_ptr_);
    transport_driver_dispatcher_.SetTransportCatalog(transport_catalog_ptr_.get());
    transport_driver_dispatcher_.SetPublishFrameworkAsyncTransportFilterBus(&publish_filter_bus_);
    transport_driver_dispatcher_.SetSubscribeFrameworkAsyncTransportFilterBus(&subscribe_filter_bus_);

    std::vector<std::string> transportDriverNameVec;

    // Initialize the specified driver according to the configuration
    for (auto& driverOptions : options_.drivers_options) {
        auto finditr = std::find_if(transport_driver_vec_.begin(), transport_driver_vec_.end(),
                                    [&driverOptions](const auto& ptr) { return ptr->Name() == driverOptions.type; });

        MW_REQUIRE(finditr != transport_driver_vec_.end(), "Invalid transport driver type '{}'", driverOptions.type);

        (*finditr)->SetTransportCatalog(transport_catalog_ptr_.get());
        (*finditr)->Initialize(driverOptions.options);

        transport_driver_dispatcher_.RegisterTransportDriver(finditr->get(),
                                                             transport_driver_capabilities_map_.at(finditr->get()));

        used_transport_driver_vec_.emplace_back(finditr->get());
        transportDriverNameVec.emplace_back((*finditr)->Name());
    }

    // Set rules
    std::vector<std::pair<std::string, std::vector<std::string>>> pubDriversRules;
    std::vector<std::pair<std::string, std::vector<std::string>>> pubFiltersRules;
    for (const auto& item : options_.pub_topics_options) {
        for (const auto& driverName : item.enable_drivers) {
            MW_REQUIRE(std::find(transportDriverNameVec.begin(), transportDriverNameVec.end(), driverName) !=
                           transportDriverNameVec.end(),
                       "Invalid transport driver type '{}' for pub topic '{}'", driverName, item.topic_name);
        }

        pubDriversRules.emplace_back(item.topic_name, item.enable_drivers);
        pubFiltersRules.emplace_back(item.topic_name, item.enable_filters);
    }
    transport_driver_dispatcher_.SetPubTopicsDriversRules(pubDriversRules);
    transport_driver_dispatcher_.SetPublishFiltersRules(pubFiltersRules);

    std::vector<std::pair<std::string, std::vector<std::string>>> subDriversRules;
    std::vector<std::pair<std::string, std::vector<std::string>>> subFiltersRules;
    for (const auto& item : options_.sub_topics_options) {
        for (const auto& driverName : item.enable_drivers) {
            MW_REQUIRE(std::find(transportDriverNameVec.begin(), transportDriverNameVec.end(), driverName) !=
                           transportDriverNameVec.end(),
                       "Invalid transport driver type '{}' for sub topic '{}'", driverName, item.topic_name);
        }

        subDriversRules.emplace_back(item.topic_name, item.enable_drivers);
        subFiltersRules.emplace_back(item.topic_name, item.enable_filters);
    }
    transport_driver_dispatcher_.SetSubTopicsDriversRules(subDriversRules);
    transport_driver_dispatcher_.SetSubscribeFiltersRules(subFiltersRules);

    // Initialize driver bus
    transport_driver_dispatcher_.Initialize();

    optionsNode = options_;

    MW_INFO("[Transport] initialized");
}

void TransportBus::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    transport_driver_dispatcher_.Start();
    transport_access_start_flag_.store(true);

    MW_INFO("[Transport] started");
}

void TransportBus::Shutdown()
{
    MW_REQUIRE(TryShutdown(),
               "Transport shutdown was vetoed or did not prepare within its "
               "timeout; resources remain intact for retry.");
}

bool TransportBus::CanShutdownFromCurrentThread() const noexcept
{
    std::lock_guard<std::mutex> shutdownLock(shutdown_mutex_);
    return CanShutdownFromCurrentThreadUnlocked();
}

bool TransportBus::CanShutdownFromCurrentThreadUnlocked() const noexcept
{
    if (state_.load() == State::kShutdown) {
        return true;
    }
    for (const auto* driver : used_transport_driver_vec_) {
        const auto capabilities = transport_driver_capabilities_map_.find(driver);
        if (capabilities != transport_driver_capabilities_map_.end() && capabilities->second.shutdown_v1 != nullptr &&
            !capabilities->second.shutdown_v1->CanShutdownFromCurrentThread()) {
            return false;
        }
    }
    return true;
}

bool TransportBus::TryPrepareShutdownUnlocked()
{
    if (state_.load() == State::kShutdown || shutdown_prepared_) {
        return true;
    }
    if (!CanShutdownFromCurrentThreadUnlocked()) {
        MW_ERROR(
            "Transport shutdown rejected on the current thread; invoke "
            "shutdown from the runtime lifecycle owner.");
        return false;
    }

    const auto prepareDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    for (const auto* driver : used_transport_driver_vec_) {
        if (prepared_shutdown_drivers_.contains(driver)) {
            continue;
        }
        const auto capabilities = transport_driver_capabilities_map_.find(driver);
        if (capabilities == transport_driver_capabilities_map_.end() || capabilities->second.shutdown_v1 == nullptr) {
            continue;
        }
        const auto remaining = std::max(
            std::chrono::duration_cast<std::chrono::milliseconds>(prepareDeadline - std::chrono::steady_clock::now()),
            std::chrono::milliseconds(0));
        if (!capabilities->second.shutdown_v1->TryPrepareShutdown(remaining)) {
            MW_ERROR(
                "Transport driver '{}' did not prepare for shutdown within "
                "the shared shutdown budget; shutdown remains retryable.",
                driver->Name());
            return false;
        }
        prepared_shutdown_drivers_.insert(driver);
    }
    shutdown_prepared_ = true;
    return true;
}

bool TransportBus::TryPrepareShutdown()
{
    std::lock_guard<std::mutex> shutdownLock(shutdown_mutex_);
    return TryPrepareShutdownUnlocked();
}

bool TransportBus::TryShutdown()
{
    std::lock_guard<std::mutex> shutdownLock(shutdown_mutex_);
    if (state_.load() == State::kShutdown) {
        return true;
    }
    if (!TryPrepareShutdownUnlocked()) {
        return false;
    }

    state_.store(State::kShutdown);

    MW_INFO("[Transport] stopped");

    const bool shutdownProfile = IsTransportShutdownProfileEnabled();
    if (shutdownProfile) {
        MW_INFO("Transport shutdown profile [enter]: access_wraps={} drivers={}", transport_access_wrap_map_.size(),
                transport_driver_vec_.size());
    }

    transport_driver_dispatcher_.Shutdown();

    if (shutdownProfile) {
        MW_INFO("Transport shutdown profile [dispatcher-done]");
    }

    transport_driver_vec_.clear();
    used_transport_driver_vec_.clear();
    // Access wrappers back the C ABI ctx pointers (SenderAccess/ReceiverAccess)
    // that user-held RAII objects such as LoanedSample still dereference after
    // Shutdown. Keep them until the bus itself is destroyed; the dispatcher
    // turns post-Shutdown calls into no-ops.
    transport_driver_capabilities_map_.clear();
    serialized_transport_capabilities_map_.clear();
    prepared_shutdown_drivers_.clear();

    transport_catalog_ptr_.reset();

    subscribe_filter_bus_.Clear();
    publish_filter_bus_.Clear();

    get_executor_func_ = nullptr;
    return true;
}

std::list<std::pair<std::string, std::string>> TransportBus::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::vector<std::vector<std::string>> pubTopicInfoTable = {{"topic", "msg type", "module", "drivers", "filters"}};

    const auto& pubTopicDriverInfo = transport_driver_dispatcher_.GetPubTopicDriverInfo();
    const auto& pubTopicIndexMap = transport_catalog_ptr_->GetPubTopicIndexMap();

    // Used to track entries with the same topic and msg_type
    std::unordered_map<util::TopicMetaKey, size_t, util::TopicMetaKey::Hash> pubTopicMsgIndices;

    for (const auto& pubTopicIndexItr : pubTopicIndexMap) {
        auto topicName = pubTopicIndexItr.first;
        auto pubTopicDriverItr = pubTopicDriverInfo.find(topicName);
        MW_REQUIRE(pubTopicDriverItr != pubTopicDriverInfo.end(), "Invalid transport catalog info.");

        auto filterNameVec = publish_filter_bus_.GetFilterNameVec(topicName);

        for (const auto& item : pubTopicIndexItr.second) {
            auto key = util::TopicMetaKey{
                .topic_name = std::string(topicName),
                .msg_type = std::string(item->info.msg_type),
            };
            auto it = pubTopicMsgIndices.find(key);

            if (it != pubTopicMsgIndices.end()) {
                pubTopicInfoTable[it->second][TOPIC_TABLE_MODULE_COLUMN] += "\n" + item->info.module_name;
            } else {
                pubTopicInfoTable.push_back({std::string(topicName), std::string(item->info.msg_type),
                                             item->info.module_name,
                                             ibmw::common::util::JoinVec(pubTopicDriverItr->second, ","),
                                             ibmw::common::util::JoinVec(filterNameVec, ",")});
                pubTopicMsgIndices.emplace(key, pubTopicInfoTable.size() - 1);
            }
        }
    }

    std::vector<std::vector<std::string>> subTopicInfoTable = {{"topic", "msg type", "module", "drivers", "filters"}};

    const auto& subTopicDriverInfo = transport_driver_dispatcher_.GetSubTopicDriverInfo();
    const auto& subTopicIndexMap = transport_catalog_ptr_->GetSubTopicIndexMap();

    std::unordered_map<util::TopicMetaKey, size_t, util::TopicMetaKey::Hash> subTopicMsgIndices;

    for (const auto& subTopicIndexItr : subTopicIndexMap) {
        auto topicName = subTopicIndexItr.first;
        auto subTopicDriverItr = subTopicDriverInfo.find(topicName);
        MW_REQUIRE(subTopicDriverItr != subTopicDriverInfo.end(), "Invalid transport catalog info.");

        auto filterNameVec = subscribe_filter_bus_.GetFilterNameVec(topicName);

        for (const auto& item : subTopicIndexItr.second) {
            auto key = util::TopicMetaKey{
                .topic_name = std::string(topicName),
                .msg_type = std::string(item->info.msg_type),
            };
            auto it = subTopicMsgIndices.find(key);

            if (it != subTopicMsgIndices.end()) {
                subTopicInfoTable[it->second][TOPIC_TABLE_MODULE_COLUMN] += "\n" + item->info.module_name;
            } else {
                subTopicInfoTable.push_back({std::string(topicName), std::string(item->info.msg_type),
                                             item->info.module_name,
                                             ibmw::common::util::JoinVec(subTopicDriverItr->second, ","),
                                             ibmw::common::util::JoinVec(filterNameVec, ",")});
                subTopicMsgIndices.emplace(key, subTopicInfoTable.size() - 1);
            }
        }
    }

    std::vector<std::string> transportDriverNameVec;
    transportDriverNameVec.reserve(transport_driver_vec_.size());
    for (const auto& item : transport_driver_vec_) {
        transportDriverNameVec.emplace_back(item->Name());
    }

    auto transportPubFilterNameVec = publish_filter_bus_.GetAllFiltersName();
    auto transportSubFilterNameVec = subscribe_filter_bus_.GetAllFiltersName();

    std::string transportSummary;
    transportSummary +=
        "  drivers: " +
        (transportDriverNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(transportDriverNameVec, ", ")) + "\n";
    transportSummary +=
        "  pub filters: " +
        (transportPubFilterNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(transportPubFilterNameVec, ", ")) +
        "\n";
    transportSummary +=
        "  sub filters: " +
        (transportSubFilterNameVec.empty() ? "(none)" : ibmw::common::util::JoinVec(transportSubFilterNameVec, ", ")) +
        "\n";

    // Append publisher table if non-empty
    if (pubTopicInfoTable.size() > 1) {
        transportSummary += "  publishers:\n" + ibmw::common::util::FormatTree(pubTopicInfoTable, true, "    ");
    }
    // Append subscriber table if non-empty
    if (subTopicInfoTable.size() > 1) {
        transportSummary += "  subscribers:\n" + ibmw::common::util::FormatTree(subTopicInfoTable, true, "    ");
    }

    std::list<std::pair<std::string, std::string>> report{{"Transport", transportSummary}};

    for (const auto& driverPtr : used_transport_driver_vec_) {
        report.splice(report.end(), driverPtr->GenInitializationReport());
    }

    return report;
}

void TransportBus::RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr)
{
    RegisterTransportDriver(std::move(transportDriverPtr), {});
}

void TransportBus::RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr,
                                           TransportDriverCapabilitiesV1 capabilities)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    transport_driver_capabilities_map_.emplace(transportDriverPtr.get(), capabilities);
    transport_driver_vec_.emplace_back(std::move(transportDriverPtr));
}

void TransportBus::RegisterTransportDriver(std::unique_ptr<TransportDriver>&& transportDriverPtr,
                                           TransportDriverCapabilitiesV1 capabilities,
                                           const SerializedTransportCapabilityV2& serializedCapability)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    MW_REQUIRE(transportDriverPtr != nullptr, "Cannot register a null transport driver.");
    MW_REQUIRE(serializedCapability.HasValidContract(),
               "Transport driver '{}' registered an invalid serialized capability "
               "contract (version {}, size {}).",
               transportDriverPtr->Name(), serializedCapability.abi_version, serializedCapability.struct_size);

    auto* driver = transportDriverPtr.get();
    const auto [capability, inserted] = serialized_transport_capabilities_map_.emplace(driver, serializedCapability);
    MW_REQUIRE(inserted, "Transport driver '{}' registered its serialized capability twice.", driver->Name());
    try {
        RegisterTransportDriver(std::move(transportDriverPtr), capabilities);
    } catch (...) {
        serialized_transport_capabilities_map_.erase(capability);
        throw;
    }
}

void TransportBus::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_executor_func_ = getExecutorFunc;
}

const TransportAccess& TransportBus::GetBusAccess(const util::ModuleDetailInfo& moduleInfo)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    auto itr = transport_access_wrap_map_.find(moduleInfo.module_name);
    if (itr != transport_access_wrap_map_.end()) {
        return itr->second->transport_handle_access;
    }

    auto emplaceRet = transport_access_wrap_map_.emplace(
        moduleInfo.module_name,
        std::make_unique<TransportAccessWrap>(moduleInfo.pkg_path, moduleInfo.module_name, *logger_ptr_,
                                              transport_driver_dispatcher_, passed_context_meta_keys_,
                                              transport_access_start_flag_));

    return emplaceRet.first->second->transport_handle_access;
}

const TransportDriverDispatcher& TransportBus::GetTransportDriverDispatcher() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return transport_driver_dispatcher_;
}

const FrameworkAsyncTransportFilterBus& TransportBus::GetPublishFilterBus() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return publish_filter_bus_;
}

const FrameworkAsyncTransportFilterBus& TransportBus::GetSubscribeFilterBus() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return subscribe_filter_bus_;
}

void TransportBus::RegisterPublishFilter(std::string_view name, FrameworkAsyncTransportFilter&& filter)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    publish_filter_bus_.RegisterFilter(name, std::move(filter));
}

void TransportBus::RegisterSubscribeFilter(std::string_view name, FrameworkAsyncTransportFilter&& filter)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    subscribe_filter_bus_.RegisterFilter(name, std::move(filter));
}

void TransportBus::AddPassedContextMetaKeys(const std::unordered_set<std::string>& keys)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");
    passed_context_meta_keys_.insert(keys.begin(), keys.end());
}

const TransportCatalog* TransportBus::GetTransportCatalog() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return transport_catalog_ptr_.get();
}

const std::vector<TransportDriver*>& TransportBus::GetUsedTransportDriver() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return used_transport_driver_vec_;
}

const SerializedTransportCapabilityV2* TransportBus::GetSerializedTransportCapability(
    const TransportDriver& driver) const noexcept
{
    const auto found = serialized_transport_capabilities_map_.find(&driver);
    return found == serialized_transport_capabilities_map_.end() ? nullptr : &found->second;
}

void TransportBus::RegisterInProcessTransport()
{
    std::unique_ptr<TransportDriver> localTransportDriverPtr = std::make_unique<InProcessTransport>();

    static_cast<InProcessTransport*>(localTransportDriverPtr.get())->RegisterGetExecutorFunc(get_executor_func_);

    static_cast<InProcessTransport*>(localTransportDriverPtr.get())->SetLogger(logger_ptr_);

    RegisterTransportDriver(std::move(localTransportDriverPtr));
}

void TransportBus::RegisterDebugLogFilter()
{
    RegisterPublishFilter("debug_log", [this](MessageFrame& msgWrapper, FrameworkAsyncTransportHandle&& h) {
        auto bufPtr = TrySerializeMsgWithCache(msgWrapper, internal::kDebugLogSerializationFormat);

        if (bufPtr) {
            auto msgStr = bufPtr->JoinToString();

            MW_INFO("Transport send a new msg. msg type: {}, topic name: {}, context: {}, msg: {}",
                    msgWrapper.info.msg_type, msgWrapper.info.topic_name, msgWrapper.ctx_ref.ToString(), msgStr);
        } else {
            MW_INFO("Transport send a new msg. msg type: {}, topic name: {}, context: {}", msgWrapper.info.msg_type,
                    msgWrapper.info.topic_name, msgWrapper.ctx_ref.ToString());
        }

        h(msgWrapper);
    });

    RegisterSubscribeFilter("debug_log", [this](MessageFrame& msgWrapper, FrameworkAsyncTransportHandle&& h) {
        auto bufPtr = TrySerializeMsgWithCache(msgWrapper, internal::kDebugLogSerializationFormat);

        if (bufPtr) {
            auto msgStr = bufPtr->JoinToString();

            MW_INFO("Transport message handler handle a new msg. msg type: {}, topic name: {}, context: {}, msg: {}",
                    msgWrapper.info.msg_type, msgWrapper.info.topic_name, msgWrapper.ctx_ref.ToString(), msgStr);
        } else {
            MW_INFO("Transport message handler handle a new msg. msg type: {}, topic name: {}, context: {}",
                    msgWrapper.info.msg_type, msgWrapper.info.topic_name, msgWrapper.ctx_ref.ToString());
        }

        h(msgWrapper);
    });
}

} // namespace ibmw::runtime::core::transport
