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

#include "engine/transport/transport_catalog.h"

#include <algorithm>

namespace ibmw::runtime::core::transport {

bool TransportCatalog::RegisterSendType(std::unique_ptr<SendTypeWrapper>&& sendTypeWrapperPtr)
{
    const auto& info = sendTypeWrapperPtr->info;

    Key key{.msg_type = info.msg_type,
            .topic_name = info.topic_name,
            .pkg_path = info.pkg_path,
            .module_name = info.module_name};

    auto emplaceRet = send_type_wrapper_map_.try_emplace(key, std::move(sendTypeWrapperPtr));

    if (!emplaceRet.second) [[unlikely]] {
        MW_WARN("Publish msg type '{}' is registered repeatedly, topic '{}', module '{}', pkg path '{}'", key.msg_type,
                key.topic_name, key.module_name, key.pkg_path);
        return false;
    }

    pub_topic_index_map_[key.topic_name].emplace_back(emplaceRet.first->second.get());

    MW_TRACE("Publish msg type '{}' is successfully registered, topic '{}', module '{}', pkg path '{}'", key.msg_type,
             key.topic_name, key.module_name, key.pkg_path);

    return true;
}

void TransportCatalog::RetireSendType(const SendTypeWrapper& sendTypeWrapper)
{
    const auto& info = sendTypeWrapper.info;
    auto findItr = send_type_wrapper_map_.find(Key{.msg_type = info.msg_type,
                                                   .topic_name = info.topic_name,
                                                   .pkg_path = info.pkg_path,
                                                   .module_name = info.module_name});
    if (findItr == send_type_wrapper_map_.end() || findItr->second.get() != &sendTypeWrapper) {
        return;
    }

    // Keys of both maps view strings owned by the wrapper, which stays alive.
    auto topicItr = pub_topic_index_map_.find(info.topic_name);
    if (topicItr != pub_topic_index_map_.end()) {
        auto& wrappers = topicItr->second;
        wrappers.erase(std::remove(wrappers.begin(), wrappers.end(), &sendTypeWrapper), wrappers.end());
        if (wrappers.empty()) {
            pub_topic_index_map_.erase(topicItr);
        }
    }
    retired_send_type_wrappers_.emplace_back(std::move(findItr->second));
    send_type_wrapper_map_.erase(findItr);
}

bool TransportCatalog::OnMessage(std::unique_ptr<MessageHandlerWrapper>&& messageHandlerPtr)
{
    const auto& info = messageHandlerPtr->info;

    Key key{.msg_type = info.msg_type,
            .topic_name = info.topic_name,
            .pkg_path = info.pkg_path,
            .module_name = info.module_name};

    auto emplaceRet = message_handler_map_.try_emplace(key, std::move(messageHandlerPtr));

    if (!emplaceRet.second) [[unlikely]] {
        MW_WARN("Msg type '{}' is subscribed repeatedly, topic '{}', module '{}', pkg path '{}'", key.msg_type,
                key.topic_name, key.module_name, key.pkg_path);
        return false;
    }

    sub_topic_index_map_[key.topic_name].emplace_back(emplaceRet.first->second.get());

    MTPKey mtpKey{.msg_type = key.msg_type, .topic_name = key.topic_name, .pkg_path = key.pkg_path};

    sub_msg_topic_pkg_index_map_[mtpKey][key.module_name] = emplaceRet.first->second.get();

    MW_TRACE("Msg type '{}' is successfully subscribed, topic '{}', module '{}', pkg path '{}'", key.msg_type,
             key.topic_name, key.module_name, key.pkg_path);

    return true;
}

bool TransportCatalog::ContainsMessageHandler(std::string_view msgType, std::string_view topicName,
                                              std::string_view pkgPath, std::string_view moduleName) const
{
    return message_handler_map_.contains(
        Key{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath, .module_name = moduleName});
}

bool TransportCatalog::EraseMessageHandler(std::string_view msgType, std::string_view topicName,
                                           std::string_view pkgPath, std::string_view moduleName)
{
    const Key key{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath, .module_name = moduleName};
    const auto handlerItr = message_handler_map_.find(key);
    if (handlerItr == message_handler_map_.end()) {
        return false;
    }

    auto* handler = handlerItr->second.get();
    if (auto topicItr = sub_topic_index_map_.find(topicName); topicItr != sub_topic_index_map_.end()) {
        auto& handlers = topicItr->second;
        handlers.erase(std::remove(handlers.begin(), handlers.end(), handler), handlers.end());
        if (handlers.empty()) {
            sub_topic_index_map_.erase(topicItr);
        }
    }

    const MTPKey mtpKey{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath};
    if (auto mtpItr = sub_msg_topic_pkg_index_map_.find(mtpKey); mtpItr != sub_msg_topic_pkg_index_map_.end()) {
        mtpItr->second.erase(moduleName);
        if (mtpItr->second.empty()) {
            sub_msg_topic_pkg_index_map_.erase(mtpItr);
        }
    }

    // The index keys are string_views into the owned wrapper, so destroy the
    // wrapper only after all secondary indexes have been removed.
    message_handler_map_.erase(handlerItr);
    return true;
}

const MessageHandlerWrapper* TransportCatalog::GetMessageHandlerWrapperPtr(std::string_view msgType,
                                                                           std::string_view topicName,
                                                                           std::string_view pkgPath,
                                                                           std::string_view moduleName) const
{
    auto findItr = message_handler_map_.find(
        Key{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath, .module_name = moduleName});

    if (findItr != message_handler_map_.end()) {
        return findItr->second.get();
    }

    return nullptr;
}

const TransportCatalog::ModuleMessageHandlerWrapperMap* TransportCatalog::GetModuleMessageHandlerWrapperMapPtr(
    std::string_view msgType, std::string_view topicName, std::string_view pkgPath) const
{
    auto findItr =
        sub_msg_topic_pkg_index_map_.find(MTPKey{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath});

    if (findItr != sub_msg_topic_pkg_index_map_.end()) {
        return &(findItr->second);
    }

    return nullptr;
}

const SendTypeWrapper* TransportCatalog::GetSendTypeWrapperPtr(std::string_view msgType, std::string_view topicName,
                                                               std::string_view pkgPath,
                                                               std::string_view moduleName) const
{
    auto findItr = send_type_wrapper_map_.find(
        Key{.msg_type = msgType, .topic_name = topicName, .pkg_path = pkgPath, .module_name = moduleName});

    if (findItr != send_type_wrapper_map_.end()) {
        return findItr->second.get();
    }

    return nullptr;
}

} // namespace ibmw::runtime::core::transport
