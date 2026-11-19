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

#include "topic_logger_ext/topic_logger_extension.h"
#include "topic_logger_ext/global.h"
#include "topic_logger_ext/topic_logger_driver.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::topic_logger_extension::TopicLoggerExtension::Options> {
    using Options = ibmw::extensions::topic_logger_extension::TopicLoggerExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        return node;
    }

    static bool decode(const Node& node, Options& rhs) { return true; }
};
} // namespace YAML

namespace ibmw::extensions::topic_logger_extension {

TopicLoggerExtension::TopicLoggerExtension()
{
    SetExtensionLogger(&g_logger);
}

bool TopicLoggerExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
    }

    core_ptr_->RegisterHook(runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kLogger),
                            [this] { RegisterTopicLoggerDriver(); });

    core_ptr_->RegisterHook(
        runtime::core::After(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kTransport), [this] {
            for (const auto& task : post_init_transport_hook_task_vec_) {
                task();
            }
        });

    core_ptr_->RegisterHook(runtime::core::BeforePhase(runtime::core::Phase::kStart), [this] {
        for (const auto& task : pre_start_hook_task_vec_) {
            task();
        }
    });

    core_ptr_->RegisterHook(runtime::core::After(runtime::core::Phase::kStart, runtime::core::Subsystem::kTransport),
                            [this] {
                                for (const auto& task : post_start_transport_hook_task_vec_) {
                                    task();
                                }
                            });

    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kStopping, runtime::core::Subsystem::kTransport), [this] {
            for (const auto& task : pre_shutdown_transport_hook_task_vec_) {
                task();
            }
        });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void TopicLoggerExtension::OnShutdown()
{
    stop_flag_ = true;
}

void TopicLoggerExtension::RegisterTopicLoggerDriver()
{
    namespace core = runtime::core;
    core_ptr_->GetLoggingSubsystem().RegisterLoggerDriverGenFunc(
        "topic_logger", [this]() -> std::unique_ptr<core::logger::LoggerDriverBase> {
            auto topicLoggerDriverPtr = std::make_unique<TopicLoggerDriver>();

            // register core
            topicLoggerDriverPtr->RegisterGetSenderRefFunc(
                [this](std::string_view topicName) -> ibmw::transport::SenderRef {
                    return ibmw::transport::TransportRef(core_ptr_->GetTransportBus().GetBusAccess().NativeHandle())
                        .GetPublisher(topicName);
                });

            // register get_executor_func
            topicLoggerDriverPtr->RegisterGetExecutorFunc(
                [this](std::string_view executorName) -> ibmw::executor::ExecutorHandle {
                    return core_ptr_->GetExecutorBus().GetExecutor(executorName);
                });

            // register publisher
            post_init_transport_hook_task_vec_.emplace_back(
                [topicLoggerDriver = topicLoggerDriverPtr.get()]() { topicLoggerDriver->RegisterLogPublisher(); });

            // set max_msg_size
            pre_start_hook_task_vec_.emplace_back(
                [topicLoggerDriver = topicLoggerDriverPtr.get()]() { topicLoggerDriver->SetMaxMsgSize(); });

            // startup publisher
            post_start_transport_hook_task_vec_.emplace_back(
                [topicLoggerDriver = topicLoggerDriverPtr.get()]() { topicLoggerDriver->StartupPublisher(); });

            // stop publisher
            pre_shutdown_transport_hook_task_vec_.emplace_back(
                [topicLoggerDriver = topicLoggerDriverPtr.get()]() { topicLoggerDriver->StopPublisher(); });

            return topicLoggerDriverPtr;
        });
}

} // namespace ibmw::extensions::topic_logger_extension

IBMW_EXT_ENTRY(ibmw::extensions::topic_logger_extension::TopicLoggerExtension)
