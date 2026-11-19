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

#include "echo_ext/echo_extension.h"

#include <string>

#include "engine/engine.h"
#include "engine/transport/transport_driver_tools.h"
#include "echo_ext/global.h"

#include "json/json.h"
#include "yaml-cpp/yaml.h"

namespace YAML {

template <>
struct convert<ibmw::extensions::echo_extension::EchoExtension::Options> {
    using Options = ibmw::extensions::echo_extension::EchoExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["type_support_pkgs"] = Node(NodeType::Sequence);
        for (const auto& typeSupportPkg : rhs.type_support_pkgs) {
            Node typeSupportPkgNode;
            typeSupportPkgNode["path"] = typeSupportPkg.path;
            node["type_support_pkgs"].push_back(typeSupportPkgNode);
        }

        node["topic_meta_list"] = Node(NodeType::Sequence);

        for (const auto& topicMeta : rhs.topic_meta_list) {
            Node topicMetaNode;
            topicMetaNode["topic"] = topicMeta.topic_name;
            topicMetaNode["msg_type"] = topicMeta.msg_type;
            topicMetaNode["echo_type"] = topicMeta.echo_type;
            node["topic_meta_list"].push_back(topicMetaNode);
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
                rhs.type_support_pkgs.emplace_back(std::move(typeSupportPkg));
            }
        }

        if (node["topic_meta_list"] && node["topic_meta_list"].IsSequence()) {
            for (const auto& topicMetaNode : node["topic_meta_list"]) {
                Options::TopicMeta topicMeta;
                topicMeta.topic_name = topicMetaNode["topic"].as<std::string>();
                topicMeta.msg_type = topicMetaNode["msg_type"].as<std::string>();
                if (topicMetaNode["echo_type"] && topicMetaNode["echo_type"].IsScalar()) {
                    topicMeta.echo_type = topicMetaNode["echo_type"].as<std::string>();
                } else {
                    topicMeta.echo_type = "json";
                }
                rhs.topic_meta_list.push_back(std::move(topicMeta));
            }
        }
        return true;
    }
};

} // namespace YAML

namespace ibmw::extensions::echo_extension {

EchoExtension::EchoExtension()
{
    SetExtensionLogger(&g_logger);
}

bool EchoExtension::OnInit(runtime::core::Engine* corePtr)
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

    for (auto& topicMeta : options_.topic_meta_list) {
        // check msg type
        auto finditr = type_support_map_.find(topicMeta.msg_type);
        MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type '{}' in any type support pkg!",
                   topicMeta.msg_type);
    }

    // check duplicate topic
    for (auto& topicMetaOption : options_.topic_meta_list) {
        runtime::core::util::TopicMetaKey key{.topic_name = topicMetaOption.topic_name,
                                              .msg_type = topicMetaOption.msg_type};

        MW_REQUIRE(topic_meta_map_.find(key) == topic_meta_map_.end(),
                   "Duplicate topic meta, topic name: {}, msg type: {}.", topicMetaOption.topic_name,
                   topicMetaOption.msg_type);

        TopicMeta topicMeta{
            .topic_name = topicMetaOption.topic_name,
            .msg_type = topicMetaOption.msg_type,
            .echo_type = topicMetaOption.echo_type,
        };
        topic_meta_map_.emplace(key, topicMeta);
    }

    core_ptr_->RegisterHook(runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kModule),
                            [this] { RegisterEchoTransport(); });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void EchoExtension::InitTypeSupport(Options::TypeSupportPkg& options)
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
}

void EchoExtension::RegisterEchoTransport()
{
    using namespace ibmw::runtime::core::transport;

    const auto& topicMetaList = topic_meta_map_;
    MW_TRACE("Echo extension has {} topics.", topicMetaList.size());

    for (const auto& topicMetaItr : topicMetaList) {
        const auto& topicMeta = topicMetaItr.second;

        auto finditr = type_support_map_.find(topicMeta.msg_type);
        MW_REQUIRE(finditr != type_support_map_.end(), "Can not find type '{}' in any type support pkg!",
                   topicMeta.msg_type);

        const auto& typeSupportWrapper = finditr->second;

        MessageHandlerWrapper msgHandler;
        msgHandler.info = TransportInfo{.msg_type = topicMeta.msg_type,
                                        .topic_name = topicMeta.topic_name,
                                        .pkg_path = typeSupportWrapper.options.path,
                                        .module_name = "core",
                                        .msg_type_support_ref = typeSupportWrapper.type_support_ref};

        msgHandler.require_cache_serialization_types.emplace(topicMeta.echo_type);
        msgHandler.callback = [echoType{topicMeta.echo_type}, this](MessageFrame& msgWrapper,
                                                                    std::function<void()>&& releaseCallback,
                                                                    const internal::CallbackInvocationEnvelopeV1*) {
            auto bufferViewPtr = ibmw::runtime::core::transport::TrySerializeMsgWithCache(msgWrapper, echoType);
            if (!bufferViewPtr) [[unlikely]] {
                MW_ERROR("Can not serialize msg type '{}' with echo type '{}'.", msgWrapper.info.msg_type, echoType);
                releaseCallback();
                return;
            }
            std::string echoStr = bufferViewPtr->JoinToString();
            if (echoType == "json") {
                FormatJson(echoStr);
            }
            if (!echoStr.empty()) [[unlikely]] {
                MW_INFO("\n---\n{}\n---\n", echoStr);
            }
            releaseCallback();
        };

        bool ret = core_ptr_->GetTransportBus().OnMessage(std::move(msgHandler));
        MW_REQUIRE(ret, "Subscribe failed!");
    }
}

void EchoExtension::FormatJson(std::string& jsonStr)
{
    Json::Value root;
    bool success = Json::Reader().parse(jsonStr, root);
    if (success) {
        jsonStr = Json::StyledWriter().write(root);
    } else [[unlikely]] {
        MW_WARN("Invalid json string, will keep original string.");
    }
}

void EchoExtension::OnShutdown()
{
    // No cleanup needed beyond what ExtensionBase handles.
}

} // namespace ibmw::extensions::echo_extension

IBMW_EXT_ENTRY(ibmw::extensions::echo_extension::EchoExtension)
