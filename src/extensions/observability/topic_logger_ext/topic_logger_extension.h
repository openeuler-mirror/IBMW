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

#include "engine/extension/extension_base.h"
#include "engine/engine.h"

namespace ibmw::extensions::topic_logger_extension {
class TopicLoggerExtension : public ExtensionBase {
public:
    struct Options {};

public:
    TopicLoggerExtension();
    ~TopicLoggerExtension() override = default;

    std::string_view Name() const noexcept override { return "topic_logger_extension"; }

    bool OnInit(runtime::core::Engine* core_ptr) override;
    void OnShutdown() override;

private:
    void RegisterTopicLoggerDriver();

private:
    std::vector<std::function<void()>> post_init_transport_hook_task_vec_;
    std::vector<std::function<void()>> post_start_transport_hook_task_vec_;
    std::vector<std::function<void()>> pre_shutdown_transport_hook_task_vec_;
    std::vector<std::function<void()>> pre_start_hook_task_vec_;

    Options options_;

    std::atomic_bool stop_flag_ = false;
};

} // namespace ibmw::extensions::topic_logger_extension
