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

#include "proxy_ext/proxy_extension.h"

#include <string>

#include "engine/transport/transport_driver_tools.h"
#include "engine/transport/message_frame.h"
#include "engine/transport/transport_catalog.h"
#include "proxy_ext/global.h"

namespace YAML {

template <>
struct convert<ibmw::extensions::proxy_extension::ProxyExtension::Options> {
    using Options = ibmw::extensions::proxy_extension::ProxyExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["type_support_pkgs"] = Node(NodeType::Sequence);
        for (const auto& typeSupportPkg : rhs.type_support_pkgs) {
            Node typeSupportPkgNode;
            typeSupportPkgNode["path"] = typeSupportPkg.path;
            node["type_support_pkgs"].push_back(typeSupportPkgNode);
        }

        node["executor"] = rhs.executor;
        node["proxy_actions"] = Node(NodeType::Sequence);

        for (const auto& proxyAction : rhs.proxy_actions) {
            Node proxyActionNode;
            proxyActionNode["name"] = proxyAction.name;
            proxyActionNode["options"] = proxyAction.options;
            node["proxy_actions"].push_back(proxyActionNode);
        }
        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["type_support_pkgs"] && node["type_support_pkgs"].IsSequence()) {
            for (const auto& typeSupportPkgNode : node["type_support_pkgs"]) {
                Options::TypeSupportPkg typeSupportPkg;
                typeSupportPkg.path = typeSupportPkgNode["path"].as<std::string>();
                rhs.type_support_pkgs.push_back(std::move(typeSupportPkg));
            }
        }

        if (node["executor"] && node["executor"].IsScalar()) {
            rhs.executor = node["executor"].as<std::string>();
        }

        if (node["proxy_actions"] && node["proxy_actions"].IsSequence()) {
            for (const auto& proxyActionNode : node["proxy_actions"]) {
                Options::ProxyAction proxyAction;
                proxyAction.name = proxyActionNode["name"].as<std::string>();
                proxyAction.options = proxyActionNode["options"];
                rhs.proxy_actions.push_back(std::move(proxyAction));
            }
        }
        return true;
    }
};

} // namespace YAML

namespace ibmw::extensions::proxy_extension {

ProxyExtension::ProxyExtension()
{
    SetExtensionLogger(&g_logger);
}

bool ProxyExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
        MW_TRACE("Load extension options.");
    }

    // type support
    for (auto& typeSupportPkg : options_.type_support_pkgs) {
        // check duplicate pkg
        auto finditr = std::find_if(options_.type_support_pkgs.begin(), options_.type_support_pkgs.end(),
                                    [&typeSupportPkg](const auto& op) {
                                        if (&typeSupportPkg == &op) {
                                            return false;
                                        }
                                        return op.path == typeSupportPkg.path;
                                    });
        MW_REQUIRE(finditr == options_.type_support_pkgs.end(), "Duplicate pkg path {}", typeSupportPkg.path);
        InitTypeSupport(typeSupportPkg);
    }
    MW_TRACE("Load {} pkg and {} type.", type_support_pkg_loader_vec_.size(), type_support_map_.size());

    // proxy action
    for (auto& proxyAction : options_.proxy_actions) {
        // check duplicate proxy action name
        auto finditr =
            std::find_if(options_.proxy_actions.begin(), options_.proxy_actions.end(), [&proxyAction](const auto& op) {
                if (&proxyAction == &op) {
                    return false;
                }
                return op.name == proxyAction.name;
            });
        MW_REQUIRE(finditr == options_.proxy_actions.end(), "Duplicate proxy action name {}", proxyAction.name);
        AddProxyAction(proxyAction);
    }

    core_ptr_->RegisterHook(runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kModule),
                            [this] {
                                for (auto& proxyActionItr : proxy_action_map_) {
                                    proxyActionItr.second->InitExecutor();
                                }
                                RegisterSubTransport();
                                RegisterPubTransport();
                            });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);
    return true;
}

void ProxyExtension::AddProxyAction(Options::ProxyAction& proxyAction)
{
    auto actionPtr = std::make_unique<ProxyAction>();

    actionPtr->RegisterGetExecutorFunc([this](std::string_view name) -> ibmw::executor::ExecutorHandle {
        return core_ptr_->GetExecutorBus().GetExecutor(name);
    });
    actionPtr->RegisterGetTypeSupportFunc([this](std::string_view name) -> ibmw::util::TypeSupportRef {
        auto finditr = type_support_map_.find(name);
        MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type support for msg type '{}'.", name);
        return finditr->second.type_support_ref;
    });
    actionPtr->Initialize(proxyAction.options);

    proxy_action_map_.emplace(proxyAction.name, std::move(actionPtr));
}

void ProxyExtension::InitTypeSupport(Options::TypeSupportPkg& options)
{
    auto loaderPtr = std::make_unique<ibmw::runtime::core::util::TypeSupportPkgLoader>();
    loaderPtr->LoadTypeSupportPkg(options.path);

    options.path = loaderPtr->GetDynamicLib().GetLibFullPath();

    auto typeSupportArray = loaderPtr->GetTypeSupportArray();
    for (const auto* item : typeSupportArray) {
        ibmw::util::TypeSupportRef typeSupportRef(item);
        auto typeName = typeSupportRef.TypeName();

        // check duplicate type
        auto finditr = type_support_map_.find(typeName);
        if (finditr != type_support_map_.end()) {
            MW_WARN("Duplicate msg type '{}' in {} and {}.", typeName, options.path, finditr->second.options.path);
            continue;
        }

        type_support_map_.emplace(
            typeName,
            TypeSupportWrapper{.options = options, .type_support_ref = typeSupportRef, .loader_ptr = loaderPtr.get()});
    }
    type_support_pkg_loader_vec_.emplace_back(std::move(loaderPtr));
    MW_TRACE("Load {} type support pkgs.", type_support_pkg_loader_vec_.size());
}

void ProxyExtension::RegisterSubTransport()
{
    using namespace ibmw::runtime::core::transport;

    for (const auto& [_, proxyAction] : proxy_action_map_) {
        const auto& actionTopicMetaMap = proxyAction->GetTopicMetaMap();
        for (const auto& [_, topicMeta] : actionTopicMetaMap) {
            auto finditr = type_support_map_.find(topicMeta.msg_type);
            MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type '{}' in any type support pkg!",
                       topicMeta.msg_type);

            const auto& typeSupportWrapper = finditr->second;

            MessageHandlerWrapper messageHandler{.info = {.msg_type = topicMeta.msg_type,
                                                          .topic_name = topicMeta.topic_name,
                                                          .pkg_path = typeSupportWrapper.options.path,
                                                          .module_name = "core",
                                                          .msg_type_support_ref = typeSupportWrapper.type_support_ref}};

            for (const auto typeList = typeSupportWrapper.type_support_ref.SerializationTypesSupportedListSpan();
                 const auto& type : typeList) {
                messageHandler.require_cache_serialization_types.emplace(type.str);
            }

            messageHandler.callback = [this, actionRawPtr = proxyAction.get()](
                                          MessageFrame& msgWrapper, std::function<void()>&& releaseCallback,
                                          const internal::CallbackInvocationEnvelopeV1*) {
                if (msgWrapper.msg_ptr == nullptr && msgWrapper.serialization_cache.size() == 0) [[unlikely]] {
                    MW_WARN("Receive empty msg, ignore it.");
                    releaseCallback();
                    return;
                }
                actionRawPtr->GetExecutor().Dispatch([this, msgWrapper,
                                                      topicMetaMap = actionRawPtr->GetTopicMetaMap()]() {
                    runtime::core::util::TopicMetaKey key{
                        .topic_name = msgWrapper.info.topic_name,
                        .msg_type = msgWrapper.info.msg_type,
                    };

                    auto finditr = topicMetaMap.find(key);
                    MW_REQUIRE(finditr != topicMetaMap.end(), "Can not find topic meta, topic name: {}, msg type: {}.",
                               key.topic_name, key.msg_type);

                    PublishToTopics(msgWrapper, key.msg_type, finditr->second.pub_topic_name);
                });
                releaseCallback();
            };
            bool ret = core_ptr_->GetTransportBus().OnMessage(std::move(messageHandler));
            MW_REQUIRE(ret, "Register subscribe transport failed!");
        }
    }
}

void ProxyExtension::PublishToTopics(const runtime::core::transport::MessageFrame& msgWrapper,
                                     const std::string& msgType, const std::vector<std::string>& pubTopicNames)
{
    using namespace ibmw::runtime::core::transport;

    for (const auto& pubTopicName : pubTopicNames) {
        runtime::core::util::TopicMetaKey pubKey{
            .topic_name = pubTopicName,
            .msg_type = msgType,
        };
        const auto& topicPubWrapper = topic_pub_wrapper_map_.find(pubKey)->second;
        MW_REQUIRE(topicPubWrapper.send_type_wrapper_ptr, "Get publish type wrapper failed!");

        ibmw::transport::Context ctx;
        MessageFrame pubMsgWrapper{
            .info = topicPubWrapper.send_type_wrapper_ptr->info,
            .msg_ptr = msgWrapper.msg_ptr,
            .ctx_ref = ctx,
        };
        pubMsgWrapper.serialization_cache = msgWrapper.serialization_cache;

        core_ptr_->GetTransportBus().Send(std::move(pubMsgWrapper));
    }
}

void ProxyExtension::RegisterPubTransport()
{
    using namespace ibmw::runtime::core::transport;

    for (auto& proxyActionItr : proxy_action_map_) {
        // register publish type
        auto& proxyAction = *(proxyActionItr.second);

        const auto& topicMetaMap = proxyAction.GetTopicMetaMap();

        for (const auto& [_, topicMeta] : topicMetaMap) {
            auto finditr = type_support_map_.find(topicMeta.msg_type);
            MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type '{}' in any type support pkg!",
                       topicMeta.msg_type);

            const auto& typeSupportWrapper = finditr->second;

            // register publish type
            for (auto& pubTopicName : topicMeta.pub_topic_name) {
                SendTypeWrapper sendTypeWrapper;
                sendTypeWrapper.info = TransportInfo{.msg_type = topicMeta.msg_type,
                                                     .topic_name = pubTopicName,
                                                     .pkg_path = typeSupportWrapper.options.path,
                                                     .module_name = "core",
                                                     .msg_type_support_ref = typeSupportWrapper.type_support_ref};

                bool ret = core_ptr_->GetTransportBus().RegisterSendType(std::move(sendTypeWrapper));
                MW_REQUIRE(ret, "Register publish type failed!");
            }
        }
        // map send_type_wrapper_ptr
        for (const auto& [_, topicMeta] : topicMetaMap) {
            for (auto& pubTopicName : topicMeta.pub_topic_name) {
                runtime::core::util::TopicMetaKey key{.topic_name = pubTopicName, .msg_type = topicMeta.msg_type};
                auto finditr = type_support_map_.find(topicMeta.msg_type);
                MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type '{}' in any type support pkg!",
                           topicMeta.msg_type);

                const auto& typeSupportWrapper = finditr->second;

                const auto* sendTypeWrapperPtr =
                    core_ptr_->GetTransportBus().GetTransportCatalog()->GetSendTypeWrapperPtr(
                        topicMeta.msg_type, pubTopicName, typeSupportWrapper.options.path, "core");

                MW_REQUIRE(sendTypeWrapperPtr, "Get publish type wrapper failed!");

                topic_pub_wrapper_map_.emplace(key, TopicPubWrapper{.send_type_wrapper_ptr = sendTypeWrapperPtr});
            }
        }
    }
}

void ProxyExtension::OnShutdown()
{
    for (auto& proxyActionItr : proxy_action_map_) {
        proxyActionItr.second->Shutdown();
    }
}

} // namespace ibmw::extensions::proxy_extension

IBMW_EXT_ENTRY(ibmw::extensions::proxy_extension::ProxyExtension)
