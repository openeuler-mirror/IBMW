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

#include "proxy_ext/proxy_action.h"

#include "proxy_ext/global.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::proxy_extension::ProxyAction::Options> {
    using Options = ibmw::extensions::proxy_extension::ProxyAction::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["executor"] = rhs.executor;

        node["topic_meta_list"] = YAML::Node();
        for (const auto& topic_meta : rhs.topic_meta_list) {
            Node topic_meta_node;
            topic_meta_node["sub_topic_name"] = topic_meta.sub_topic_name;
            topic_meta_node["pub_topic_name"] = topic_meta.pub_topic_name;
            topic_meta_node["msg_type"] = topic_meta.msg_type;
            node["topic_meta_list"].push_back(topic_meta_node);
        }

        return node;
    }
    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        rhs.executor = node["executor"].as<std::string>();

        if (node["topic_meta_list"]) {
            const auto& topic_meta_list = node["topic_meta_list"];
            if (topic_meta_list.IsSequence()) {
                for (const auto& topic_meta_node : topic_meta_list) {
                    Options::TopicMeta topic_meta;
                    topic_meta.sub_topic_name = topic_meta_node["sub_topic_name"].as<std::string>();
                    topic_meta.pub_topic_name = topic_meta_node["pub_topic_name"].as<std::vector<std::string>>();
                    topic_meta.msg_type = topic_meta_node["msg_type"].as<std::string>();
                    rhs.topic_meta_list.push_back(topic_meta);
                }
            }
        }
        return true;
    }
};

} // namespace YAML

namespace ibmw::extensions::proxy_extension {
void ProxyAction::Initialize(YAML::Node options)
{
    if (options && !options.IsNull()) {
        options_ = options.as<Options>();
    }

    for (auto& topic_meta : options_.topic_meta_list) {
        // check msg type
        auto type_support_ref = get_type_support_func_(topic_meta.msg_type);
        MW_REQUIRE(type_support_ref, "Can not get type support for msg type '{}'.", topic_meta.msg_type);

        // check duplicate topic meta
        runtime::core::util::TopicMetaKey key{.topic_name = topic_meta.sub_topic_name, .msg_type = topic_meta.msg_type};

        MW_REQUIRE(topic_meta_map_.find(key) == topic_meta_map_.end(),
                   "Duplicate topic meta, topic name: {}, msg type: {}.", topic_meta.sub_topic_name,
                   topic_meta.msg_type);

        TopicMeta topic_meta_info{.topic_name = topic_meta.sub_topic_name,
                                  .msg_type = topic_meta.msg_type,
                                  .pub_topic_name = topic_meta.pub_topic_name};
        topic_meta_map_.emplace(key, topic_meta_info);

        // check duplicate pub topic name
        for (const auto& pub_topic_name : topic_meta.pub_topic_name) {
            runtime::core::util::TopicMetaKey pub_key{.topic_name = pub_topic_name, .msg_type = topic_meta.msg_type};
            MW_REQUIRE(pub_topic_name_set_.find(pub_key) == pub_topic_name_set_.end(),
                       "Duplicate pub topic name: {}, msg type: {}.", pub_topic_name, topic_meta.msg_type);
            pub_topic_name_set_.insert(pub_key);
        }
    }
}

void ProxyAction::InitExecutor()
{
    executor_ = get_executor_func_(options_.executor);

    MW_REQUIRE(executor_, "Can not get executor {}.", options_.executor);

    MW_REQUIRE(executor_.ThreadSafe(), "Proxy executor {} is not thread safe!", options_.executor);
}

void ProxyAction::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& get_executor_func)
{
    get_executor_func_ = get_executor_func;
}

void ProxyAction::RegisterGetTypeSupportFunc(
    const std::function<ibmw::util::TypeSupportRef(std::string_view)>& get_type_support_func)
{
    get_type_support_func_ = get_type_support_func;
}

void ProxyAction::Shutdown()
{
    MW_INFO("Proxy action shutdown.");
}

} // namespace ibmw::extensions::proxy_extension
