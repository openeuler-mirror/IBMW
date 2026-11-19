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

#include "topic_logger_ext/topic_logger_driver.h"
#include "cpp/util/json_type_support.h"
#include "base/string_util.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::topic_logger_extension::TopicLoggerDriver::Options> {
    using Options = ibmw::extensions::topic_logger_extension::TopicLoggerDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["module_filter"] = rhs.module_filter;
        node["interval_ms"] = rhs.interval_ms;
        node["timer_executor_name"] = rhs.timer_executor_name;
        node["topic"] = rhs.topic_name;
        node["max_msg_size"] = rhs.max_msg_size;
        node["max_msg_count"] = rhs.max_msg_count;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["interval_ms"]) {
            rhs.interval_ms = node["interval_ms"].as<uint32_t>();
        }
        if (node["module_filter"]) {
            rhs.module_filter = node["module_filter"].as<std::string>();
        }
        if (node["max_msg_size"]) {
            rhs.max_msg_size = node["max_msg_size"].as<size_t>();
        }
        if (node["max_msg_count"]) {
            rhs.max_msg_count = node["max_msg_count"].as<size_t>();
        }

        rhs.topic_name = node["topic"].as<std::string>();
        rhs.timer_executor_name = node["timer_executor_name"].as<std::string>();

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::topic_logger_extension {

void TopicLoggerDriver::Initialize(YAML::Node optionsNode)
{
    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // register timer
    MW_ASSERT(!options_.timer_executor_name.empty(), "Timer executor name is empty.");

    timer_executor_ = get_executor_func_(options_.timer_executor_name);
    MW_ASSERT(timer_executor_, "Invalid timer executor name: {}", options_.timer_executor_name);
    MW_ASSERT(timer_executor_.SupportsTimedDispatch(), "Timer executor {} must support timer schedule.",
              options_.timer_executor_name);

    using LogData = ibmw::protocols::topic_logger::LogData;

    static const std::string kMsgTypeName = "json:" + std::string(LogData::kTypeName);

    auto timerTask = [this]() {
        std::unique_ptr<LogData> logDataPtr;

        {
            std::unique_lock<std::mutex> lck(mutex_);
            // if no log data, then stop timer to avoid unnecessary work
            if (!current_log_data_) [[unlikely]] {
                publish_flag_ = false;
                timer_ptr_->Cancel();
                return;
            }

            // swap
            current_log_data_.swap(logDataPtr);

            // fill header
            logDataPtr->header.time_stamp = ibmw::common::util::GetCurTimestampNs();
            logDataPtr->header.sequence_num = sequence_num_++;
            logDataPtr->dropped_count = dropped_msg_count_;

            dropped_msg_count_ = 0;
        }

        ibmw::transport::Context ctx;
        ctx.SetSerializationType("json");
        log_publisher_.Send(kMsgTypeName, ctx, static_cast<const void*>(logDataPtr.get()));
    };

    timer_ptr_ = ibmw::executor::CreateTimer(timer_executor_, std::chrono::milliseconds(options_.interval_ms),
                                             std::move(timerTask), false);
    optionsNode = options_;

    run_flag_.store(true);
}

void TopicLoggerDriver::Log(const runtime::core::logger::LogDataWrapper& logDataWrapper) noexcept
{
    try {
        if (!run_flag_.load()) [[unlikely]] {
            return;
        }

        if (!CheckLog(logDataWrapper)) [[unlikely]] {
            return;
        }

        using SingleLogData = ibmw::protocols::topic_logger::SingleLogData;
        using LogData = ibmw::protocols::topic_logger::LogData;

        // fill single log data
        SingleLogData singleLogData;
        singleLogData.module_name = std::string(logDataWrapper.module_name);
        singleLogData.thread_id = logDataWrapper.thread_id;
        singleLogData.time_point = logDataWrapper.t.time_since_epoch().count();
        singleLogData.level = static_cast<ibmw::protocols::topic_logger::LogLevel>(logDataWrapper.lvl);
        singleLogData.line = logDataWrapper.line;
        singleLogData.file_name = logDataWrapper.file_name;
        singleLogData.function_name = logDataWrapper.function_name;

        const auto* logDataPtrRaw = logDataWrapper.log_data;
        size_t usedMsgSize =
            common::util::SafeUtf8TruncationLength(logDataPtrRaw, logDataWrapper.log_data_size, max_msg_size_);
        singleLogData.message = std::string(logDataPtrRaw, usedMsgSize);

        {
            std::unique_lock<std::mutex> lck(mutex_);
            // if current_log_data_ is null, then create a new one
            if (!current_log_data_) [[unlikely]] {
                current_log_data_ = std::make_unique<LogData>();
            }

            // check current data size
            if (current_log_data_->logs.size() >= options_.max_msg_count) [[unlikely]] {
                dropped_msg_count_++;
                return;
            }

            current_log_data_->logs.emplace_back(std::move(singleLogData));

            // if timer is stop, then reset it
            if (!publish_flag_) [[unlikely]] {
                publish_flag_ = true;
                timer_ptr_->Reset();
            }
        }
    } catch (const std::exception& e) {
        (void)fprintf(stderr, "Log get exception: %s\n", e.what());
    }
}

bool TopicLoggerDriver::CheckLog(const runtime::core::logger::LogDataWrapper& logDataWrapper)
{
    {
        std::shared_lock lock(module_filter_map_mutex_);
        auto findItr = module_filter_map_.find(logDataWrapper.module_name);
        if (findItr != module_filter_map_.end()) {
            return findItr->second;
        }
    }

    bool ifLog = false;

    try {
        if (std::regex_match(logDataWrapper.module_name.begin(), logDataWrapper.module_name.end(),
                             std::regex(options_.module_filter, std::regex::ECMAScript))) {
            ifLog = true;
        }
    } catch (const std::exception& e) {
        // module_name is a string_view and need not be NUL-terminated.
        (void)fprintf(stderr, "Regex get exception, expr: %s, string: %.*s, exception info: %s\n",
                      options_.module_filter.c_str(), static_cast<int>(logDataWrapper.module_name.size()),
                      logDataWrapper.module_name.data(), e.what());
    }

    std::unique_lock lock(module_filter_map_mutex_);
    module_filter_map_.emplace(logDataWrapper.module_name, ifLog);

    return ifLog;
}

void TopicLoggerDriver::RegisterLogPublisher()
{
    using LogData = ibmw::protocols::topic_logger::LogData;

    log_publisher_ = get_publisher_ref_func_(options_.topic_name);
    MW_ASSERT(log_publisher_, "Failed to get publisher for topic: {}", options_.topic_name);

    bool ret = log_publisher_.RegisterSendType(ibmw::json::GetJsonMessageTypeSupport<LogData>());
    MW_ASSERT(ret, "Register publish type failed.");
}

} // namespace ibmw::extensions::topic_logger_extension
