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

#include "record_playback_ext/record_playback_extension.h"

#include <set>
#include <string>
#include <utility>

#include "cpp/service/rpc_handle.h"
#include "cpp/executor/executor.h"
#include "cpp/util/type_support.h"
#include "extension_api/extension_logger.h"
#include "extension_api/ibmw_extension_main.h"
#include "extension_api/ibmw_extension_runtime.h"
#include "extension_api/ibmw_runtime_graph.h"
#include "record_playback_ext/global.h"
#include "base/time_util.h"
#include "record_playback_ext/playback_action.h"
#include "record_playback_ext/record_action.h"
#include "record_playback_ext/service.h"
#include "record_playback_ext/runtime/runtime_playback_stream.h"

namespace ibmw::extensions::record_playback_extension {

using ibmw::runtime::core::runtime_graph::TopicAdvertisement;

class RecordPlaybackExtension : public ibmw::EngineExtensionBase {
public:
    struct Options {
        std::string service_name;
        std::string timer_executor;
        ibmw::extension::RuntimeGraphOptions graph_options;
        struct RecordActionOptions {
            std::string name;
            YAML::Node options;
        };
        std::vector<RecordActionOptions> record_actions;
        struct PlaybackActionOptions {
            std::string name;
            YAML::Node options;
        };
        std::vector<PlaybackActionOptions> playback_actions;
    };

    RecordPlaybackExtension();
    ~RecordPlaybackExtension() override = default;
    std::string_view Name() const noexcept override { return "record_playback_extension"; }
    bool Initialize(runtime::core::Engine*) noexcept override { return false; }
    uint32_t RequiredRuntimeAbi() const noexcept override { return ibmw::extension::kRuntimeAbiVersionV2; }
    bool InitializeRuntime(ibmw::extension::RuntimeV2* runtime) noexcept override;
    void Shutdown() noexcept override;

private:
    void RegisterRpcService();
    void RegisterRecordTransport();
    void RegisterPlaybackTransport();
    void RegisterRuntimePlaybackTransport();
    void PublishRuntimePlaybackMessage(const TopicAdvertisement& advertisement,
                                       ibmw::transport::SerializedMessage&& message);
    void StartRuntimePlayback();
    void StopRuntimePlayback();
    void CreateRecordActions();
    void CreatePlaybackActions();
    void RegisterPlaybackHandlers();
    void RegisterLifecycleHooks();
    void InitActionExecutors();
    void StartActions();
    void ShutdownActions();
    ibmw::extension::PublisherHandle RegisterPlaybackPublisher(const TopicMeta& topicMeta);

    Options options_;
    ibmw::extension::RuntimeGraphV1* graph_ = nullptr;
    ibmw::extension::RuntimeV2* runtime_ = nullptr;
    bool initialized_ = false;
    std::unique_ptr<RecordPlaybackServiceImpl> service_ptr_;
    ibmw::executor::ExecutorHandle timer_executor_ref_;

    ibmw::util::TypeSupportRef FindTypeSupport(std::string_view msgType, std::string_view packagePath = {}) const;
    std::string TypeSupportPackage(std::string_view msgType, std::string_view packagePath = {}) const;
    std::unique_ptr<RuntimePlaybackServer> runtime_playback_server_;
    std::unordered_map<std::string, ibmw::extension::PublisherHandle> runtime_playback_publishers_;
    std::unordered_map<std::string_view, std::unique_ptr<RecordAction>> record_action_map_;
    std::unordered_map<std::string_view, std::unique_ptr<PlaybackAction>> playback_action_map_;
};

} // namespace ibmw::extensions::record_playback_extension

namespace YAML {

template <>
struct convert<ibmw::extensions::record_playback_extension::RecordPlaybackExtension::Options> {
    using Options = ibmw::extensions::record_playback_extension::RecordPlaybackExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["service_name"] = rhs.service_name;
        node["timer_executor"] = rhs.timer_executor;

        const auto& graph = rhs.graph_options;
        if (graph.enabled) {
            node["enable_runtime_agent"] = *graph.enabled;
        }
        if (graph.runtime_id) {
            node["runtime_id"] = *graph.runtime_id;
        }
        if (graph.registry_path) {
            node["runtime_registry_path"] = graph.registry_path->string();
        }
        for (const auto& path : graph.type_support_pkgs) {
            Node package;
            package["path"] = path;
            node["type_support_pkgs"].push_back(package);
        }

        node["record_actions"] = YAML::Node();
        for (const auto& recordAction : rhs.record_actions) {
            Node recordActionNode;
            recordActionNode["name"] = recordAction.name;
            recordActionNode["options"] = recordAction.options;
            node["record_actions"].push_back(recordActionNode);
        }

        node["playback_actions"] = YAML::Node();
        for (const auto& playbackAction : rhs.playback_actions) {
            Node playbackActionNode;
            playbackActionNode["name"] = playbackAction.name;
            playbackActionNode["options"] = playbackAction.options;
            node["playback_actions"].push_back(playbackActionNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["service_name"]) {
            rhs.service_name = node["service_name"].as<std::string>();
        }

        if (node["timer_executor"]) {
            rhs.timer_executor = node["timer_executor"].as<std::string>();
        }

        auto& graph = rhs.graph_options;
        if (node["enable_runtime_agent"]) {
            graph.enabled = node["enable_runtime_agent"].as<bool>();
        }
        if (node["runtime_id"]) {
            graph.runtime_id = node["runtime_id"].as<std::string>();
        }
        if (node["runtime_registry_path"]) {
            graph.registry_path = node["runtime_registry_path"].as<std::string>();
        }
        if (node["type_support_pkgs"] && node["type_support_pkgs"].IsSequence()) {
            for (const auto& package : node["type_support_pkgs"]) {
                graph.type_support_pkgs.push_back(package["path"].as<std::string>());
            }
        }

        if (node["record_actions"] && node["record_actions"].IsSequence()) {
            for (const auto& recordActionNode : node["record_actions"]) {
                auto recordAction = Options::RecordActionOptions{.name = recordActionNode["name"].as<std::string>(),
                                                                 .options = recordActionNode["options"]};

                rhs.record_actions.emplace_back(std::move(recordAction));
            }
        }

        if (node["playback_actions"] && node["playback_actions"].IsSequence()) {
            for (const auto& playbackActionNode : node["playback_actions"]) {
                auto playbackAction = Options::PlaybackActionOptions{
                    .name = playbackActionNode["name"].as<std::string>(), .options = playbackActionNode["options"]};

                rhs.playback_actions.emplace_back(std::move(playbackAction));
            }
        }
        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::record_playback_extension {

namespace {

constexpr std::string_view kRuntimePlaybackModule = "ibmw-bag-agent";

std::string PlaybackPublisherKey(std::string_view topic, std::string_view msgType)
{
    return std::string(topic) + '\0' + std::string(msgType);
}

void EnsureRuntimePlaybackPublisherRules(ibmw::extension::RuntimeV2& runtime)
{
    auto messaging = runtime.GetRuntimeOptions("messaging");
    if (!messaging || !messaging["subscribers"] || !messaging["subscribers"].IsSequence()) {
        return;
    }

    YAML::Node publishers = messaging["publishers"];
    if (!publishers || !publishers.IsSequence()) {
        publishers = YAML::Node(YAML::NodeType::Sequence);
    }
    for (const auto& subscriber : messaging["subscribers"]) {
        if (!subscriber["topic"] || !subscriber["enable_drivers"]) {
            continue;
        }
        const std::string topic = subscriber["topic"].as<std::string>();
        const auto existing = std::find_if(publishers.begin(), publishers.end(), [&topic](const auto& publisher) {
            return publisher["topic"] && publisher["topic"].template as<std::string>() == topic;
        });
        if (existing != publishers.end()) {
            continue;
        }
        YAML::Node publisher;
        publisher["topic"] = topic;
        publisher["enable_drivers"] = YAML::Clone(subscriber["enable_drivers"]);
        if (subscriber["enable_filters"]) {
            publisher["enable_filters"] = YAML::Clone(subscriber["enable_filters"]);
        }
        publishers.push_back(std::move(publisher));
    }
    messaging["publishers"] = std::move(publishers);
}

using RecordFunc = std::function<void(uint64_t, ibmw::extension::MessageView&)>;

RecordFunc MakeRecordFunc(RecordAction& recordAction, const TopicMeta& topicMeta)
{
    // record_action outlives the subscription: actions are destroyed with
    // the extension after the transport has stopped, and AddRecord is a
    // no-op once the kStopping hook has shut the action down.
    return [&recordAction, topicId{topicMeta.id}, serializationType{topicMeta.serialization_type}](
               uint64_t curTimestamp, ibmw::extension::MessageView& msgWrapper) {
        auto bufferViewPtr = msgWrapper.acquire_serialized(serializationType);
        if (!bufferViewPtr) [[unlikely]] {
            MW_WARN("Can not serialize msg type '{}' with serialization type '{}'.", msgWrapper.msg_type,
                    serializationType);
            return;
        }
        // Parsed in place (no string copies); malformed values from the
        // peer are recorded as 0 instead of throwing on this thread.
        const auto pubTs =
            RecordAction::ParsePubMeta(msgWrapper.context.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP));
        const auto pubSeq =
            RecordAction::ParsePubMeta(msgWrapper.context.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ));
        if (!pubTs || !pubSeq) [[unlikely]] {
            MW_WARN_INTERVAL(5000, "Malformed publisher timestamp/sequence on '{}', recorded as 0.",
                             msgWrapper.msg_type);
        }

        recordAction.AddRecord(RecordAction::OneRecord{.topic_index = topicId,
                                                       .log_timestamp = curTimestamp,
                                                       .pub_timestamp = pubTs.value_or(0),
                                                       // MCAP message sequence numbers are 32-bit.
                                                       .pub_sequence = static_cast<uint32_t>(pubSeq.value_or(0)),
                                                       .buffer_view_ptr = bufferViewPtr});
    };
}

// One subscription feeds every record action of the topic.
ibmw::extension::RuntimeV2::MessageCallback MakeRecordCallback(std::vector<RecordFunc>& recordFuncVec)
{
    if (recordFuncVec.size() == 1) {
        return [recordFunc{std::move(recordFuncVec[0])}](ibmw::extension::MessageView& msgWrapper,
                                                         std::function<void()>&& releaseCallback) {
            auto curTimestamp = ibmw::common::util::GetCurTimestampNs();

            recordFunc(curTimestamp, msgWrapper);

            releaseCallback();
        };
    } else {
        return [recordFuncVec{std::move(recordFuncVec)}](ibmw::extension::MessageView& msgWrapper,
                                                         std::function<void()>&& releaseCallback) {
            auto curTimestamp = ibmw::common::util::GetCurTimestampNs();

            for (const auto& recordFunc : recordFuncVec) {
                recordFunc(curTimestamp, msgWrapper);
            }

            releaseCallback();
        };
    }
}

struct PlaybackPublisher {
    ibmw::extension::PublisherHandle publisher;
    std::string serialization_type;
};

using PlaybackPublisherMap = std::unordered_map<uint64_t, PlaybackPublisher>;

void SendPlaybackRecord(ibmw::extension::RuntimeV2& runtime, const PlaybackPublisherMap& publishers,
                        const PlaybackAction::OneRecord& record)
{
    auto finditr = publishers.find(record.topic_index);
    if (finditr == publishers.end()) [[unlikely]] {
        MW_WARN("Invalid topic id: {}.", record.topic_index);
        return;
    }

    const auto& serializationType = finditr->second.serialization_type;

    ibmw::transport::Context ctx;
    runtime.Send(finditr->second.publisher, ctx, serializationType, record.buffer_view_ptr);
}

} // namespace

RecordPlaybackExtension::RecordPlaybackExtension() = default;

bool RecordPlaybackExtension::InitializeRuntime(ibmw::extension::RuntimeV2* runtime) noexcept
{
    try {
        MW_REQUIRE(runtime != nullptr && runtime->AbiVersion() == ibmw::extension::kRuntimeAbiVersionV2,
                   "Record/playback requires Runtime capability V2.");
        runtime_ = runtime;
        auto* graphAccess = dynamic_cast<ibmw::extension::RuntimeGraphAccessV1*>(runtime_);
        MW_REQUIRE(graphAccess, "Record/playback requires Runtime Graph capability V1.");
        graph_ = &graphAccess->GetRuntimeGraph();
        YAML::Node extensionOptionsNode = runtime_->GetExtensionOptions(Name());

        if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
            options_ = extensionOptionsNode.as<Options>();
        }
        graph_->ApplyFallbackOptions(options_.graph_options);
        auto& runtimeGraph = *graph_;
        if (runtimeGraph.Enabled()) {
            EnsureRuntimePlaybackPublisherRules(*runtime_);
        }

        CreateRecordActions();
        CreatePlaybackActions();
        RegisterPlaybackHandlers();
        RegisterLifecycleHooks();

        extensionOptionsNode = options_;
        runtime_->UpdateExtensionOptions(Name(), extensionOptionsNode);

        runtime_->RegisterHook({ibmw::extension::RuntimePhase::kInitialize, ibmw::extension::RuntimeSubsystem::kLogger,
                                ibmw::extension::RuntimeHookTiming::kAfter},
                               [this] { g_logger.Set(runtime_->GetLogger()); });
        runtime_->RegisterHook({ibmw::extension::RuntimePhase::kStopping, ibmw::extension::RuntimeSubsystem::kLogger,
                                ibmw::extension::RuntimeHookTiming::kBefore},
                               [] { g_logger.Set({}); });

        initialized_ = true;
        return true;
    } catch (const std::exception& error) {
        MW_ERROR("Record/playback initialization failed: {}", error.what());
        return false;
    }
}

void RecordPlaybackExtension::CreateRecordActions()
{
    for (auto& recordActionOptions : options_.record_actions) {
        // Check duplicate record
        auto finditr = std::find_if(options_.record_actions.begin(), options_.record_actions.end(),
                                    [&recordActionOptions](const auto& op) {
                                        if (&recordActionOptions == &op) {
                                            return false;
                                        }
                                        return op.name == recordActionOptions.name;
                                    });
        MW_REQUIRE(finditr == options_.record_actions.end(), "Duplicate record action {}", recordActionOptions.name);

        auto actionPtr = std::make_unique<RecordAction>();

        actionPtr->RegisterGetExecutorFunc([this](std::string_view executorName) -> ibmw::executor::ExecutorHandle {
            return runtime_->GetExecutor(executorName);
        });
        actionPtr->RegisterGetTypeSupportFunc(
            [this](std::string_view msgType) -> ibmw::util::TypeSupportRef { return FindTypeSupport(msgType); });
        actionPtr->RegisterGetSchemaSupportFunc([this](std::string_view msgType, std::string_view serializationType) {
            return graph_->FindSchema(msgType, serializationType);
        });
        actionPtr->Initialize(recordActionOptions.options);

        record_action_map_.emplace(recordActionOptions.name, std::move(actionPtr));
    }
}

void RecordPlaybackExtension::CreatePlaybackActions()
{
    for (auto& playbackActionOptions : options_.playback_actions) {
        // Check for duplicate playback
        auto finditr = std::find_if(options_.playback_actions.begin(), options_.playback_actions.end(),
                                    [&playbackActionOptions](const auto& op) {
                                        if (&playbackActionOptions == &op) {
                                            return false;
                                        }
                                        return op.name == playbackActionOptions.name;
                                    });
        MW_REQUIRE(finditr == options_.playback_actions.end(), "Duplicate playback action {}",
                   playbackActionOptions.name);

        auto actionPtr = std::make_unique<PlaybackAction>();

        actionPtr->RegisterGetExecutorFunc([this](std::string_view executorName) -> ibmw::executor::ExecutorHandle {
            return runtime_->GetExecutor(executorName);
        });
        actionPtr->RegisterGetTypeSupportFunc(
            [this](std::string_view msgType) -> ibmw::util::TypeSupportRef { return FindTypeSupport(msgType); });
        actionPtr->Initialize(playbackActionOptions.options);

        playback_action_map_.emplace(playbackActionOptions.name, std::move(actionPtr));
    }
}

void RecordPlaybackExtension::RegisterPlaybackHandlers()
{
    graph_->HideModulePublishers(std::string(kRuntimePlaybackModule));
    graph_->SetStartPlaybackHandler([this](const TopicAdvertisement& advertisement) {
        MW_REQUIRE(runtime_playback_server_, "Runtime playback server is unavailable.");
        return runtime_playback_server_->StartSession(advertisement);
    });
    graph_->SetStopPlaybackHandler([this](std::string_view sessionId) {
        return runtime_playback_server_ && runtime_playback_server_->StopSession(sessionId);
    });
}

void RecordPlaybackExtension::RegisterLifecycleHooks()
{
    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kInitialize, ibmw::extension::RuntimeSubsystem::kModule,
                            ibmw::extension::RuntimeHookTiming::kBefore},
                           [this] {
                               RegisterRpcService();
                               RegisterRecordTransport();
                               RegisterPlaybackTransport();
                           });

    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kInitialize, ibmw::extension::RuntimeSubsystem::kExecutor,
                            ibmw::extension::RuntimeHookTiming::kAfter},
                           [this] { InitActionExecutors(); });

    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kInitialize, ibmw::extension::RuntimeSubsystem::kModule,
                            ibmw::extension::RuntimeHookTiming::kAfter},
                           [this] { RegisterRuntimePlaybackTransport(); });

    runtime_->RegisterHook(
        {ibmw::extension::RuntimePhase::kInitialize, ibmw::extension::RuntimeSubsystem::kRuntimeGraph,
         ibmw::extension::RuntimeHookTiming::kAfter},
        [this] { StartRuntimePlayback(); });

    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kStopping, ibmw::extension::RuntimeSubsystem::kRuntimeGraph,
                            ibmw::extension::RuntimeHookTiming::kAfter},
                           [this] { StopRuntimePlayback(); });

    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kStart, ibmw::extension::RuntimeSubsystem::kAll,
                            ibmw::extension::RuntimeHookTiming::kAfter},
                           [this] { StartActions(); });

    runtime_->RegisterHook({ibmw::extension::RuntimePhase::kStopping, ibmw::extension::RuntimeSubsystem::kAll,
                            ibmw::extension::RuntimeHookTiming::kBefore},
                           [this] { ShutdownActions(); });
}

void RecordPlaybackExtension::InitActionExecutors()
{
    if (record_action_map_.size() != 0) {
        timer_executor_ref_ = runtime_->GetExecutor(options_.timer_executor);
        MW_REQUIRE(timer_executor_ref_, "Can not get executor {}!", options_.timer_executor);
        MW_REQUIRE(timer_executor_ref_.SupportsTimedDispatch(), "Executor {} didn't support TimerSchedule!",
                   options_.timer_executor);
    }
    for (auto& itr : record_action_map_) {
        itr.second->InitExecutor(timer_executor_ref_);
    }
    for (auto& itr : playback_action_map_) {
        itr.second->InitExecutor();
    }
}

void RecordPlaybackExtension::StartActions()
{
    for (auto& itr : record_action_map_) {
        itr.second->Start();
    }
    for (auto& itr : playback_action_map_) {
        itr.second->Start();
    }
}

void RecordPlaybackExtension::ShutdownActions()
{
    for (auto& itr : playback_action_map_) {
        itr.second->Shutdown();
    }

    for (auto& itr : record_action_map_) {
        itr.second->Shutdown();
    }
}

void RecordPlaybackExtension::Shutdown() noexcept
{
    if (!initialized_) {
        return;
    }
    try {
        StopRuntimePlayback();

        for (auto& itr : playback_action_map_) {
            itr.second->Shutdown();
        }

        for (auto& itr : record_action_map_) {
            itr.second->Shutdown();
        }
    } catch (const std::exception& error) {
        MW_ERROR("Record/playback shutdown failed: {}", error.what());
    }
}

void RecordPlaybackExtension::StartRuntimePlayback()
{
    auto& runtimeGraph = *graph_;
    if (!runtimeGraph.Enabled() || runtime_playback_server_) {
        return;
    }
    const auto& registration = runtimeGraph.Registration();
    const auto& runtimeId = registration.runtime_id;
    runtime_playback_server_ = std::make_unique<RuntimePlaybackServer>(
        runtimeId, runtimeGraph.RegistryPath(), [this](const TopicAdvertisement& advertisement, auto&& message) {
            PublishRuntimePlaybackMessage(advertisement, std::move(message));
        });
    runtime_playback_server_->Start();
}

void RecordPlaybackExtension::StopRuntimePlayback()
{
    if (runtime_playback_server_) {
        runtime_playback_server_->Shutdown();
        runtime_playback_server_.reset();
    }
}

ibmw::util::TypeSupportRef RecordPlaybackExtension::FindTypeSupport(std::string_view msgType,
                                                                    std::string_view packagePath) const
{
    return graph_->FindTypeSupport(msgType, packagePath);
}

std::string RecordPlaybackExtension::TypeSupportPackage(std::string_view msgType, std::string_view packagePath) const
{
    return graph_->TypeSupportPackage(msgType, packagePath);
}

void RecordPlaybackExtension::RegisterRpcService()
{
    service_ptr_ = std::make_unique<RecordPlaybackServiceImpl>();

    if (!options_.service_name.empty()) {
        service_ptr_->SetServiceName(options_.service_name);
    }

    service_ptr_->SetRecordActionMap(&record_action_map_);
    service_ptr_->SetPlaybackActionMap(&playback_action_map_);

    auto serviceRef = ibmw::rpc::ServiceRef(runtime_->GetRpcHandle());

    bool ret = serviceRef.RegisterService(service_ptr_.get());
    MW_CHECK_ERROR(ret, "Register service failed.");
}

void RecordPlaybackExtension::RegisterRecordTransport()
{
    struct Wrapper {
        std::unordered_set<std::string> require_cache_serialization_types;
        std::vector<RecordFunc> record_func_vec;
    };

    std::unordered_map<ibmw::transport::TopicMetaKey, Wrapper, ibmw::transport::TopicMetaKey::Hash> recordFuncMap;

    for (auto& recordActionItr : record_action_map_) {
        auto& recordAction = *(recordActionItr.second);

        const auto& topicMetaMap = recordAction.GetTopicMetaMap();

        // RecordFunc
        for (const auto& topicMetaItr : topicMetaMap) {
            const auto& topicMeta = topicMetaItr.second;

            RecordFunc recordFunc = MakeRecordFunc(recordAction, topicMeta);

            auto& item = recordFuncMap[topicMetaItr.first];
            item.require_cache_serialization_types.emplace(topicMeta.serialization_type);
            item.record_func_vec.emplace_back(std::move(recordFunc));
        }
    }

    // Subscribe
    for (auto& recordFuncItr : recordFuncMap) {
        const auto& key = recordFuncItr.first;
        auto& wrapper = recordFuncItr.second;

        const auto typeSupportRef = FindTypeSupport(key.msg_type);
        MW_REQUIRE(typeSupportRef, "Cannot find TypeSupport for record type '{}'.", key.msg_type);
        const auto packagePath = TypeSupportPackage(key.msg_type);

        // Small optimization
        auto& recordFuncVec = wrapper.record_func_vec;
        ibmw::extension::SubscriptionOptions subscription{
            .topic = key.topic_name,
            .msg_type = key.msg_type,
            .package_path = packagePath,
            .module_name = "core",
            .type_support = typeSupportRef,
            .required_serialization_types = wrapper.require_cache_serialization_types};
        ibmw::extension::RuntimeV2::MessageCallback callback = MakeRecordCallback(recordFuncVec);

        bool ret = runtime_->Subscribe(std::move(subscription), std::move(callback));
        MW_REQUIRE(ret, "Subscribe failed!");
    }
}

ibmw::extension::PublisherHandle RecordPlaybackExtension::RegisterPlaybackPublisher(const TopicMeta& topicMeta)
{
    const auto typeSupportRef = FindTypeSupport(topicMeta.msg_type);
    MW_REQUIRE(typeSupportRef, "Cannot find TypeSupport for playback type '{}'.", topicMeta.msg_type);
    const auto packagePath = TypeSupportPackage(topicMeta.msg_type);

    const auto publisher = runtime_->RegisterPublisher({.topic = topicMeta.topic_name,
                                                        .msg_type = topicMeta.msg_type,
                                                        .package_path = packagePath,
                                                        .module_name = "core",
                                                        .type_support = typeSupportRef});
    MW_REQUIRE(publisher, "Register publisher failed for playback topic '{}'.", topicMeta.topic_name);
    return publisher;
}

void RecordPlaybackExtension::RegisterPlaybackTransport()
{
    // RegisterPublisher returns the existing publisher for a topic that an
    // earlier action already registered, so one pass registers and collects.
    for (auto& playbackActionItr : playback_action_map_) {
        PlaybackPublisherMap topicIdWrapperMap;

        auto& playbackAction = *(playbackActionItr.second);
        const auto& topicMetaMap = playbackAction.GetTopicMetaMap();

        for (const auto& topicMetaItr : topicMetaMap) {
            const auto& topicMeta = topicMetaItr.second;
            topicIdWrapperMap.emplace(topicMeta.id,
                                      PlaybackPublisher{.publisher = RegisterPlaybackPublisher(topicMeta),
                                                        .serialization_type = topicMeta.serialization_type});
        }

        playbackAction.RegisterPubRecordFunc(
            [this, topicIdWrapperMap{std::move(topicIdWrapperMap)}](const PlaybackAction::OneRecord& record) {
                SendPlaybackRecord(*runtime_, topicIdWrapperMap, record);
            });
    }
}

void RecordPlaybackExtension::RegisterRuntimePlaybackTransport()
{
    for (const auto& subscriber : runtime_->GetTransportEndpoints()) {
        if (subscriber.published) {
            continue;
        }
        {
            const auto& topicName = subscriber.topic;
            const std::string key = PlaybackPublisherKey(topicName, subscriber.msg_type);
            if (runtime_playback_publishers_.contains(key)) {
                continue;
            }

            const auto publisher = runtime_->RegisterPublisher({.topic = subscriber.topic,
                                                                .msg_type = subscriber.msg_type,
                                                                .package_path = subscriber.package_path,
                                                                .module_name = std::string(kRuntimePlaybackModule),
                                                                .type_support = subscriber.type_support});
            MW_REQUIRE(publisher, "Register Runtime playback publisher failed for topic '{}'.", topicName);
            runtime_playback_publishers_.emplace(key, publisher);
        }
    }
}

void RecordPlaybackExtension::PublishRuntimePlaybackMessage(const TopicAdvertisement& advertisement,
                                                            ibmw::transport::SerializedMessage&& message)
{
    const auto publisher = runtime_playback_publishers_.find(
        PlaybackPublisherKey(advertisement.topic.topic, advertisement.topic.msg_type));
    MW_REQUIRE(publisher != runtime_playback_publishers_.end(),
               "No Runtime playback publisher is registered for topic '{}'.", advertisement.topic.topic);
    MW_REQUIRE(message.payload != nullptr && message.topic.serialization_type == advertisement.topic.serialization_type,
               "Playback serialization does not match topic '{}'.", advertisement.topic.topic);

    ibmw::transport::Context context;
    context.SetMetaValue("ibmw.playback_session", message.identity.source_id);
    runtime_->Send(publisher->second, context, message.topic.serialization_type, std::move(message.payload));
}

} // namespace ibmw::extensions::record_playback_extension

extern "C" IBMW_CORE_EXTENSION_EXPORT ibmw_ext_entry_v3_t IbmwExtEntryV3()
{
    using Extension = ibmw::extensions::record_playback_extension::RecordPlaybackExtension;
    return ibmw_ext_entry_v3_t{.abi_version = kIbmwExtensionAbiVersionV3,
                               .struct_size = sizeof(ibmw_ext_entry_v3_t),
                               .create = []() -> ibmw::EngineExtensionBase* { return new Extension(); },
                               .destroy = [](const ibmw::EngineExtensionBase* extension) { delete extension; }};
}
